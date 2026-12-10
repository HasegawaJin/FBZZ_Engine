/// @file    RenderCpuTraceCsv.cpp
/// @brief   描画 CPU 計測の記録を CSV の文字列に整え、停止後にファイルへ書き出す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderCpuTraceInternal.hpp"

#include <Core/Util/FileIO.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <realtimeapiset.h>
#endif

namespace fbzz::renderer::cpu_trace {

using namespace trace_detail;

namespace {

// 以下の 3 つ (PhaseName / SourceName / WaitName) は、CSV に書く名前。列挙値をそのまま配列の添字にしているので、列挙の並びと一致させておく。
const char* PhaseName(Phase phase)
{
    constexpr std::array names{"outside", "setup", "skin", "extract", "environment-pipeline", "graph", "post-cleanup", "view-inclusive"};
    return names[static_cast<size_t>(phase)];
}
const char* SourceName(Source source)
{
    constexpr std::array names{"unknown", "buffer-get", "batch-static", "batch-deformed", "batch-flush"};
    return names[static_cast<size_t>(source)];
}
const char* WaitName(WaitKind kind)
{
    constexpr std::array names{"unspecified", "slot", "acceptance", "completion", "drain"};
    return names[static_cast<size_t>(kind)];
}

// CSV 用に、文字列を引用符で囲む (中の " は "" にする)。
std::string Quote(const char* text)
{
    std::string result = "\"";
    for (const char* character = text; *character; ++character) {
        if (*character == '"') {
            result += '"';
        }
        result += *character;
    }
    return result + '"';
}

// CSV の行の先頭の共通の列 (種類・スレッド・フレーム・ビュー・段階・待ちの種類など) を書く。
void Prefix(std::ostringstream& output, const Capture& capture, const char* type, const Context& context)
{
    output << type << ',' << context.threadId << ',' << context.applicationFrame << ',' << context.resourceFrame << ','
        << context.token << ',' << context.viewOrdinal << ',' << context.parentViewOrdinal << ',' << context.viewId << ',' << context.resourceInstance << ','
        << context.resourceEpoch << ',' << context.sceneGeneration << ',' << context.outputId << ',' << context.outputGeneration << ','
        << (context.worker ? "worker" : "producer") << ',' << context.depth << ',' << PhaseName(context.phase) << ','
        << SourceName(context.source) << ',' << Quote(capture.apis[context.api].data()) << ',' << WaitName(context.waitKind) << ',';
}

/// @note すべての行は同じ列の構成 (スキーマ) を共有する。汎用の値の列は指標名で区別し、パケットの実行と破棄は別の行にする。
/// @brief CSV の指標 1 行ぶんの値。
struct MetricRow {
    const char* name = ""; ///< 指標名。
    uint64_t value = 0; ///< 指標の値。
    uint64_t auxiliary = 0; ///< 補助の値 (呼び出し回数など)。
    bool available = true; ///< 測れたか。
    uint64_t serial = 0; ///< パケットの通し番号。
    uint64_t commands = 0; ///< パケットのコマンド数。
    bool accepted = false; ///< パケットが受理されたか。
    bool complete = true; ///< 区間が完結したか。
};

/// @brief パケットの区間を書くときに付ける追加情報。
struct IntervalExtra {
    uint64_t serial = 0; ///< パケットの通し番号。
    uint64_t commands = 0; ///< パケットのコマンド数。
    bool accepted = false; ///< パケットが受理されたか。
    bool elapsedAvailable = true; ///< 経過時間が測れたか。
    bool complete = false; ///< 区間の計測が完了したか。完了していなければ経過時間は無効として書く。
};

/// @brief CSV に指標 1 行を書く。row.name は指標名、row.value が値、row.available が「測れたか」。
void Metric(std::ostringstream& output, const Capture& capture, const char* type, const Context& context, const MetricRow& row)
{
    Prefix(output, capture, type, context);
    output << row.name << ',' << row.value << ',' << row.auxiliary << ',' << row.available << ',' << row.serial << ',' << row.commands << ','
        << row.accepted << ',' << row.complete << ',' << capture.incomplete << ',' << capture.dropped << '\n';
}

// 区間 1 つを、壁時計・カーネル・ユーザー・サイクルの 4 行に分けて書く。
void IntervalRows(std::ostringstream& output, const Capture& capture, const char* type, const Context& context,
    const Interval& interval, const IntervalExtra& extra)
{
    const auto write = [&](const char* name, uint64_t value, bool available) {
        Metric(output, capture, type, context,
            {name, value, 0, available, extra.serial, extra.commands, extra.accepted, extra.complete});
    };
    const bool elapsed = extra.complete && extra.elapsedAvailable;
    write("wall-ns", interval.wall, elapsed);
    write("kernel-100ns", interval.kernel, interval.cpu);
    write("user-100ns", interval.user, interval.cpu);
    write("cpu-cycles", interval.cycles, elapsed && interval.cyclesAvailable);
}

// 書き出してよい状態か。まだ書いていない、書き出し中でない、出力先がある、実行中の範囲とワーカーが無い、全スレッドが止まっている、をすべて満たすときだけ true。
bool CanExportCapture(const Capture& capture)
{
    if (capture.exported || capture.exporting || capture.output.empty() || capture.activeScopes || capture.activeWorkers) {
        return false;
    }
    for (const auto& entry : capture.threads) {
        if (entry.address && !entry.stopped) {
            return false;
        }
    }
    return true;
}

// 計測フレーム数と標本数が合わない、または完了していないパケットがあれば、計測を「不完全」とする。
void MarkIncompleteCapture(Capture& capture)
{
    if (capture.frames != capture.samples) {
        capture.incomplete = true;
    }
    for (uint32_t i = 0; i < capture.packetCount; ++i) {
        if (!capture.packets[i].complete) {
            capture.incomplete = true;
        }
    }
}

// 最初に、設定値 (計測フレーム数・warmup・stride・時計を読んだ回数など) と、フェーズごとの区間の行を書く。
void WriteMetaRows(std::ostringstream& output, const Global& state, const Capture& capture)
{
    const Context meta{};
    Metric(output, capture, "meta", meta, {"selected-frames", capture.frames, capture.samples});
    Metric(output, capture, "meta", meta, {"warmup", capture.warmup});
    Metric(output, capture, "meta", meta, {"stride", capture.stride});
    Metric(output, capture, "meta", meta, {"cpu-queries", state.cpuQueries.load(std::memory_order_relaxed)});
    Metric(output, capture, "meta", meta, {"wall-queries", state.wallQueries.load(std::memory_order_relaxed)});
    Metric(output, capture, "meta", meta, {"cycle-queries", state.cycleQueries.load(std::memory_order_relaxed)});
    Metric(output, capture, "meta", meta, {"os-cpu-time-coarse", 1});
    Metric(output, capture, "meta", meta, {"cycle-counter-raw", 1});
    Metric(output, capture, "meta", meta, {"mutex-timing", capture.timeMutex});
    for (uint32_t i = 0; i < capture.phaseCount; ++i) {
        IntervalRows(output, capture, "phase", capture.phases[i].context, capture.phases[i].interval,
            {.complete = capture.phases[i].complete});
    }
}

// 集計ごとに、待ち・ミューテックスの待ち・カウンターの行を書く。名前は Counter 列挙の並びと同じ順。
void WriteDomainRows(std::ostringstream& output, const Capture& capture)
{
    constexpr std::array counterNames{"sync-calls", "cpu-frame-wait-calls", "buffer-producer", "buffer-worker", "buffer-invalid",
        "buffer-detached", "empty-submit", "packets", "commands", "source-operations"};
    for (uint32_t i = 0; i < capture.domainCount; ++i) {
        const auto& row = capture.domains[i];
        Metric(output, capture, "wait", row.context, {"calls", row.calls, row.notReady});
        Metric(output, capture, "wait", row.context, {"inclusive-ns", row.inclusive});
        Metric(output, capture, "wait", row.context, {"leaf-ns", row.leaf, 0, row.leafAvailable});
        Metric(output, capture, "wait", row.context, {"pump-ns", row.pump, row.pumpCalls});
        Metric(output, capture, "wait", row.context, {"max-wait-depth", row.maxWaitDepth, row.reentrantWaits});
        Metric(output, capture, "acquire", row.context, {"execution-mutex-ns", row.executionAcquire, 0, capture.timeMutex});
        Metric(output, capture, "acquire", row.context, {"thread-mutex-ns", row.threadAcquire, 0, capture.timeMutex});
        for (size_t counter = 0; counter < COUNTER_COUNT; ++counter) {
            if (row.counters[counter]) {
                Metric(output, capture, "counter", row.context, {counterNames[counter], row.counters[counter]});
            }
        }
    }
}

// パケットごとの、実行と破棄の区間の行を書く。
void WritePacketRows(std::ostringstream& output, const Capture& capture)
{
    for (uint32_t i = 0; i < capture.packetCount; ++i) {
        const auto& row = capture.packets[i];
        auto context = row.context;
        context.worker = true;
        IntervalRows(output, capture, "packet-execute", context, row.execute, {row.serial, row.commands, row.accepted, row.executeFinished, row.complete});
        IntervalRows(output, capture, "packet-destroy", context, row.destroy, {row.serial, row.commands, row.accepted, row.destroyFinished, row.complete});
    }
}

// CSV の全文 (ヘッダー行と、設定値・待ち・パケットの各行) を組み立てて返す。
std::string BuildCsvText(const Global& state, const Capture& capture)
{
    std::ostringstream output;
    output << "rowType,threadLifetimeId,applicationFrame,resourceFrame,token,viewOrdinal,parentViewOrdinal,viewId,resourceInstance,resourceEpoch,sceneGeneration,outputId,outputGeneration,role,depth,phase,source,api,waitKind,metric,value,auxiliary,available,packetSerial,commandCount,accepted,rowComplete,captureIncomplete,dropped\n";
    WriteMetaRows(output, state, capture);
    WriteDomainRows(output, capture);
    WritePacketRows(output, capture);
    return output.str();
}

} // namespace

// 計測結果を CSV に書き出す。描画スレッドが止まり、実行中の範囲が無いときだけ書く。書けたら計測を無効にする。
// 欠けやあふれがあれば「不完全」の列に印を付ける。ファイルは途中状態が残らないよう、一時ファイル経由で書く (WriteTextAtomic)。
bool WriteCsvAfterStop()
{
    if (!IsEnabled()) {
        return false;
    }
    auto& state = State();
    std::string outputPath, contents;
    {
        std::lock_guard lock(state.mutex);
        auto& capture = *state.capture;
        if (!CanExportCapture(capture)) {
            return false;
        }
        MarkIncompleteCapture(capture);
        contents = BuildCsvText(state, capture);
        outputPath = capture.output;
        capture.exporting = true;
    }
    // ロックの外で、ファイルへ書く。時間がかかる処理の間に、他のスレッドを待たせないため。
    const bool written = util::file_io::WriteTextAtomic(outputPath, contents);
    {
        std::lock_guard lock(state.mutex);
        state.capture->exporting = false;
        state.capture->exported = written;
        if (written) {
            state.enabled.store(false, std::memory_order_release);
        }
    }
    if (!written) {
        std::fprintf(stderr, "FBZZ render CPU trace CSV write failed: %s\n", outputPath.c_str());
    }
    return written;
}

} // namespace fbzz::renderer::cpu_trace
