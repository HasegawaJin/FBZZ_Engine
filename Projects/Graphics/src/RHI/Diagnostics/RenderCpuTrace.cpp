/// @file    RenderCpuTrace.cpp
/// @brief   有効にしたときだけ、描画スレッドの待ち時間・OS 上の CPU 実行時間・ワーカーの処理単位を分けて CSV に記録する (件数に上限あり)。
/// @author  Hasegawa Jin
/// @date    2026-10-13
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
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
namespace {

// このファイルは、描画の CPU 側の処理時間を、一部のフレームだけ抜き出して記録し、CSV へ書き出す計測ツール (環境変数で有効化する)。
// 「どの待ち (同期・排出など) に、どれだけ時間を使ったか」を、スレッド・ビュー・段階ごとに集計する。
constexpr uint32_t INVALID_ROW = UINT32_MAX, DOMAIN_TABLE_SIZE = MAX_DOMAINS * 2;
constexpr size_t COUNTER_COUNT = static_cast<size_t>(Counter::COUNT);
using Context = detail::Context;
using Stamp = detail::Stamp;

// 計測対象のスレッドの記録。何フレーム見たか、いま受け取り待ちのパケットはどれか、など。
struct ThreadEntry {
    const void* address = nullptr;
    uint64_t id = 0, framesSeen = 0, serial = 0;
    uint32_t pendingPacket = INVALID_ROW;
    bool stopped = false;
};
// 時間の区間 1 つ分。壁時計の時間 (wall)・カーネル時間・ユーザー時間・CPU サイクル数。取得できなかった項目は available の旗が false。
struct Interval {
    uint64_t wall = 0, kernel = 0, user = 0, cycles = 0;
    bool cpu = false, cyclesAvailable = false;
};
// 段階 (準備・グラフ実行など) ごとの区間の行。
struct PhaseRow {
    Context context{};
    Interval interval{};
    bool complete = false;
};
// 同じ文脈 (スレッド・ビュー・段階・待ちの種類など) ごとの集計の行。待ちの回数・時間・カウンターを持つ。
struct DomainRow {
    Context context{};
    std::array<uint64_t, COUNTER_COUNT> counters{};
    uint64_t calls = 0, notReady = 0, inclusive = 0, leaf = 0, pumpCalls = 0, pump = 0;
    uint64_t executionAcquire = 0, threadAcquire = 0;
    uint64_t maxWaitDepth = 0, reentrantWaits = 0;
    bool leafAvailable = true;
};
// 描画スレッドが受け取ったパケット 1 つの記録。実行にかかった時間と、破棄にかかった時間。
struct PacketRow {
    Context context{};
    uint64_t serial = 0, commands = 0;
    Interval execute{}, destroy{};
    bool accepted = false, started = false, executeFinished = false, destroyFinished = false, complete = false;
};
// 計測全体の状態。warmup (最初に捨てるフレーム数)・stride (何フレームおきに計測するか)・samples (計測するフレーム数) と、集計の表を持つ。
// 表はすべて固定サイズの配列で、足りなくなったら Drop で「不完全」の印を付ける (計測のために動的にメモリを確保して、計測対象を乱さないため)。
struct Capture {
    uint32_t warmup = 210, stride = 15, samples = 12, packetLimit = MAX_PACKETS;
    std::string output;
    std::array<ThreadEntry, MAX_THREADS> threads{};
    std::array<PhaseRow, MAX_PHASES> phases{};
    std::array<DomainRow, MAX_DOMAINS> domains{};
    std::array<uint32_t, DOMAIN_TABLE_SIZE> domainTable{};
    std::array<PacketRow, MAX_PACKETS> packets{};
    std::array<std::array<char, MAX_API_ORIGIN_BYTES>, MAX_API_ORIGINS> apis{};
    uint32_t frames = 0, views = 0, phaseCount = 0, domainCount = 0, packetCount = 0, apiCount = 1;
    uint64_t dropped = 0, activeScopes = 0, activeWorkers = 0;
    bool incomplete = false, exported = false, exporting = false, timeMutex = false;
};
// 計測のグローバルな状態。ミューテックスで守り、有効かどうかの旗は、軽く読めるよう atomic にする。
struct Global {
    std::mutex mutex;
    std::unique_ptr<Capture> capture;
    std::atomic<bool> enabled{false};
    std::atomic<uint64_t> lifetimeId{0}, cpuQueries{0}, wallQueries{0}, cycleQueries{0};
    bool environmentInitialized = false;
};

// 計測の状態の唯一のインスタンスを返す。
Global& State()
{
    static Global state;
    return state;
}
// いま実行中のスレッドの文脈 (どのフレーム・ビュー・段階の中か)。スレッドごとに別の値を持つ。
thread_local Context s_context{};
thread_local WaitScope* s_wait = nullptr;

/// @note 収集用のミューテックスの中では、RHI を呼ばず、描画・実行用のミューテックスを取らず、描画スレッドを待たない (デッドロックを避けるため)。
/// @note 共有された行の読み書きはすべてこのミューテックスで守る。パケットの完了は、既存の描画スレッドへの通知より前に公開する。
// 記録しきれなかった (表が満杯など) ことを記録する。出力に「不完全」の印が付く。
void Drop(Capture& capture)
{
    capture.incomplete = true;
    if (capture.dropped != std::numeric_limits<uint64_t>::max()) {
        ++capture.dropped;
    }
}

// 値に足す。あふれる場合は最大値で止め、不完全の印を付ける。
void Add(Capture& capture, uint64_t& value, uint64_t amount)
{
    if (amount > std::numeric_limits<uint64_t>::max() - value) {
        value = std::numeric_limits<uint64_t>::max();
        Drop(capture);
    } else {
        value += amount;
    }
}

// いまの壁時計の時間 (ナノ秒)。単調に進む時計 (steady_clock) を使い、呼んだ回数も数える。
uint64_t WallNow()
{
    State().wallQueries.fetch_add(1, std::memory_order_relaxed);
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

// いまのスレッドを区別する番号。
uint64_t CurrentThreadIdentity()
{
#if defined(_WIN32)
    return GetCurrentThreadId();
#else
    return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

// 時刻の記録 (壁時計・スレッドの CPU 時間・サイクル数) をまとめて読む。Windows の GetThreadTimes と QueryThreadCycleTime を使う。
Stamp ReadStamp()
{
    Stamp stamp;
    stamp.wall = WallNow();
    stamp.thread = CurrentThreadIdentity();
    auto& state = State();
    state.cpuQueries.fetch_add(1, std::memory_order_relaxed);
    state.cycleQueries.fetch_add(1, std::memory_order_relaxed);
#if defined(_WIN32)
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetThreadTimes(GetCurrentThread(), &creation, &exit, &kernel, &user)) {
        stamp.kernel = (static_cast<uint64_t>(kernel.dwHighDateTime) << 32) | kernel.dwLowDateTime;
        stamp.user = (static_cast<uint64_t>(user.dwHighDateTime) << 32) | user.dwLowDateTime;
        stamp.cpuAvailable = true;
    }
    // 計測は、既存の粗い区切りでだけ呼ぶ。サイクル数は、GetThreadTimes の刻み (粗い分解能) とは独立した値。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-querythreadcycletime
    ULONG64 cycles = 0;
    if (QueryThreadCycleTime(GetCurrentThread(), &cycles)) {
        stamp.cycles = cycles;
        stamp.cyclesAvailable = true;
    }
#endif
    return stamp;
}

// 2 つの記録の差を区間にする。別のスレッドで読んだ、または値が戻っていた場合は、CPU 時間・サイクルを「使えない」とする。
Interval Difference(const Stamp& before, const Stamp& after)
{
    Interval result;
    result.wall = after.wall >= before.wall ? after.wall - before.wall : 0;
    result.cpu = before.cpuAvailable && after.cpuAvailable && before.thread == after.thread
        && after.kernel >= before.kernel && after.user >= before.user;
    if (result.cpu) {
        result.kernel = after.kernel - before.kernel;
        result.user = after.user - before.user;
    }
    result.cyclesAvailable = before.cyclesAvailable && after.cyclesAvailable && before.thread == after.thread
        && after.cycles >= before.cycles;
    if (result.cyclesAvailable) {
        result.cycles = after.cycles - before.cycles;
    }
    return result;
}

// スレッドの記録を、識別用のアドレスから探す。
ThreadEntry* FindThread(Capture& capture, const void* address)
{
    for (auto& entry : capture.threads) {
        if (entry.address == address) {
            return &entry;
        }
    }
    return nullptr;
}

// スレッドを登録する。登録済みならそれを返し、空きがなければ記録を諦めて nullptr。
ThreadEntry* Register(Capture& capture, const void* address)
{
    if (auto* entry = FindThread(capture, address)) {
        return entry;
    }
    for (auto& entry : capture.threads) {
        if (entry.address) {
            continue;
        }
        entry = {};
        entry.address = address;
        entry.id = State().lifetimeId.fetch_add(1, std::memory_order_relaxed) + 1;
        return &entry;
    }
    Drop(capture);
    return nullptr;
}

// API の名前 (文字列) を表に登録して、番号で扱えるようにする。同じ名前なら同じ番号。長すぎる・表が満杯なら 0。
uint16_t InternApi(Capture& capture, const char* api)
{
    if (!api) {
        return s_context.api;
    }
    size_t size = 0;
    while (size < MAX_API_ORIGIN_BYTES && api[size]) {
        ++size;
    }
    if (size == MAX_API_ORIGIN_BYTES) {
        Drop(capture);
        return 0;
    }
    for (uint32_t i = 1; i < capture.apiCount; ++i) {
        if (std::strcmp(capture.apis[i].data(), api) == 0) {
            return static_cast<uint16_t>(i);
        }
    }
    if (capture.apiCount == MAX_API_ORIGINS) {
        Drop(capture);
        return 0;
    }
    const auto index = capture.apiCount++;
    std::memcpy(capture.apis[index].data(), api, size + 1);
    return static_cast<uint16_t>(index);
}

// FNV-1a (簡単なハッシュ方式) で、ハッシュ値に 1 つ混ぜる。
uint64_t Mix(uint64_t hash, uint64_t value)
{
    return (hash ^ value) * ::fbzz::util::FNV1A_64_PRIME;
}
// 2 つの文脈が、集計上同じ区分かを返す。
bool SameDomain(const Context& a, const Context& b)
{
    return a.threadId == b.threadId && a.token == b.token && a.viewOrdinal == b.viewOrdinal
        && a.phase == b.phase && a.source == b.source && a.api == b.api && a.waitKind == b.waitKind && a.worker == b.worker;
}

// 文脈に対応する集計の行を探し、なければ作る。ハッシュ表 (オープンアドレス法: 衝突したら次の空きを順に探す) で引く。満杯なら INVALID_ROW。
uint32_t Domain(Capture& capture, const Context& context)
{
    uint64_t hash = Mix(Mix(Mix(::fbzz::util::FNV1A_64_OFFSET_BASIS, context.threadId), context.token), context.viewOrdinal);
    hash = Mix(Mix(Mix(Mix(Mix(hash, static_cast<uint8_t>(context.phase)), static_cast<uint8_t>(context.source)),
        context.api), static_cast<uint8_t>(context.waitKind)), context.worker);
    for (uint32_t probe = 0; probe < DOMAIN_TABLE_SIZE; ++probe) {
        auto& slot = capture.domainTable[(hash + probe) % DOMAIN_TABLE_SIZE];
        if (slot && SameDomain(capture.domains[slot - 1].context, context)) {
            return slot - 1;
        }
        if (slot) {
            continue;
        }
        if (capture.domainCount == MAX_DOMAINS) {
            Drop(capture);
            return INVALID_ROW;
        }
        const auto row = capture.domainCount++;
        capture.domains[row].context = context;
        slot = row + 1;
        return row;
    }
    Drop(capture);
    return INVALID_ROW;
}

// いまの文脈に対応する集計の行を、ロックして取得する。
uint32_t CurrentDomain()
{
    auto& state = State();
    std::lock_guard lock(state.mutex);
    return Domain(*state.capture, s_context);
}

// 新しい段階の行を作る。
uint32_t NewPhase(Capture& capture, Phase phase)
{
    if (capture.phaseCount == MAX_PHASES) {
        Drop(capture);
        return INVALID_ROW;
    }
    const auto row = capture.phaseCount++;
    capture.phases[row].context = s_context;
    capture.phases[row].context.phase = phase;
    return row;
}

// 段階の行に、終了時刻との差を書き込んで、完了とする。
void EndPhase(uint32_t row, const Stamp& start, const Stamp& end)
{
    if (row == INVALID_ROW) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& phase = state.capture->phases[row];
    phase.interval = Difference(start, end);
    phase.context.viewId = s_context.viewId;
    phase.complete = true;
}

// 環境変数の値を返す。無ければ空文字列。MSVC では、安全版 (_dupenv_s) を使う。
std::string Environment(const char* name)
{
#if defined(_MSC_VER)
    char* value = nullptr;
    size_t size = 0;
    if (_dupenv_s(&value, &size, name) != 0 || !value) {
        return {};
    }
    std::string result(value);
    std::free(value);
    return result;
#else
    const auto* value = std::getenv(name);
    return value ? value : "";
#endif
}

// 環境変数から、範囲 [minimum, maximum] の整数設定を読む。数字以外・範囲外・未設定なら fallback。
uint32_t BoundedSetting(const char* name, uint32_t fallback, uint32_t minimum, uint32_t maximum)
{
    const auto value = Environment(name);
    if (value.empty()) {
        return fallback;
    }
    uint64_t parsed = 0;
    for (const auto character : value) {
        if (character < '0' || character > '9') {
            return fallback;
        }
        parsed = parsed * 10 + static_cast<uint32_t>(character - '0');
        if (parsed > maximum) {
            return fallback;
        }
    }
    return parsed >= minimum ? static_cast<uint32_t>(parsed) : fallback;
}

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

// 計測が有効か。
bool IsEnabled()
{
    return State().enabled.load(std::memory_order_acquire);
}
// いまのスレッドが、計測対象に選ばれたフレームの中かを返す。
bool HasSelectedFrame()
{
    return IsEnabled() && s_context.token != 0;
}

// 環境変数から計測の設定を読み、有効にする。FBZZ_RENDER_CPU_TRACE_OUTPUT (出力先) が無ければ無効のまま。1 回だけ実行する。
// 最初の 210 フレームは捨て (起動直後の不安定な期間)、15 フレームおきに 12 フレームを計測するのが既定。
void InitializeFromEnvironment()
{
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (state.environmentInitialized) {
        return;
    }
    state.environmentInitialized = true;
    const auto output = Environment("FBZZ_RENDER_CPU_TRACE_OUTPUT");
    if (output.empty()) {
        return;
    }
    state.capture = std::make_unique<Capture>();
    auto& capture = *state.capture;
    capture.output = output;
    capture.warmup = BoundedSetting("FBZZ_RENDER_CPU_TRACE_WARMUP", 210, 0, 1000000);
    capture.stride = BoundedSetting("FBZZ_RENDER_CPU_TRACE_STRIDE", 15, 1, 10000);
    capture.samples = BoundedSetting("FBZZ_RENDER_CPU_TRACE_SAMPLES", 12, 1, MAX_SELECTED_FRAMES);
    capture.timeMutex = Environment("FBZZ_RENDER_CPU_TRACE_MUTEX_TIMING") == "1";
    state.enabled.store(true, std::memory_order_release);
}

// 計測対象のスレッドを登録する。
void RegisterThread(const void* thread)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (!state.capture->exported && !state.capture->exporting) {
        (void)Register(*state.capture, thread);
    }
}

// スレッドの登録を外す。停止の記録なしで外れた場合は、不完全とする。
void UnregisterThread(const void* thread)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (auto* entry = FindThread(*state.capture, thread)) {
        if (!entry->stopped) {
            Drop(*state.capture);
        }
        *entry = {};
    }
}

// スレッドが停止したことを記録する。CSV の書き出しは、全スレッドが止まってから行う。
void ThreadStopped(const void* thread)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (auto* entry = FindThread(*state.capture, thread)) {
        entry->stopped = true;
    }
}

// 1 フレームの開始。このフレームを計測するかを決める (warmup を過ぎ、stride おきで、まだ samples に達していないとき)。選ばれたらスレッドの文脈に番号を付ける。
void BeginFrame(const void* thread, uint64_t applicationFrame)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    s_context = {};
    if (capture.exported || capture.exporting) {
        return;
    }
    auto* entry = Register(capture, thread);
    if (!entry) {
        return;
    }
    const auto ordinal = entry->framesSeen++;
    if (ordinal < capture.warmup || (ordinal - capture.warmup) % capture.stride || capture.frames >= capture.samples) {
        return;
    }
    s_context.threadId = entry->id;
    s_context.applicationFrame = applicationFrame;
    s_context.token = ++capture.frames;
}

// 現在の文脈の集計に、カウンター (同期の回数など) を足す。
void Count(Counter counter, uint64_t amount)
{
    if (!HasSelectedFrame()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    const auto row = Domain(*state.capture, s_context);
    if (row != INVALID_ROW) {
        Add(*state.capture, state.capture->domains[row].counters[static_cast<size_t>(counter)], amount);
    }
}

// 範囲の間だけ、操作の由来 (source) と API 名を文脈に設定する。preserveSource なら、すでに由来が決まっていれば上書きしない。
SourceScope::SourceScope(Source source, const char* api, bool preserveSource)
{
    if (!HasSelectedFrame()) {
        return;
    }
    m_active = true;
    m_previousSource = s_context.source;
    m_previousApi = s_context.api;
    if (!preserveSource || s_context.source == Source::UNKNOWN) {
        s_context.source = source;
    }
    if (api) {
        auto& state = State();
        std::lock_guard lock(state.mutex);
        s_context.api = InternApi(*state.capture, api);
    }
    {
        auto& state = State();
        std::lock_guard lock(state.mutex);
        ++state.capture->activeScopes;
    }
    if (!preserveSource) {
        Count(Counter::SOURCE_OPERATIONS);
    }
}
// 文脈を元に戻す。
SourceScope::~SourceScope()
{
    if (!m_active) {
        return;
    }
    s_context.source = m_previousSource;
    s_context.api = m_previousApi;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    --state.capture->activeScopes;
}
// 範囲の間だけ、待ちの種類を文脈に設定する。
WaitKindScope::WaitKindScope(WaitKind kind)
{
    if (!HasSelectedFrame()) {
        return;
    }
    m_active = true;
    m_previous = s_context.waitKind;
    s_context.waitKind = kind;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    ++state.capture->activeScopes;
}
// 待ちの種類を元に戻す。
WaitKindScope::~WaitKindScope()
{
    if (!m_active) {
        return;
    }
    s_context.waitKind = m_previous;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    --state.capture->activeScopes;
}

// ビュー (カメラ 1 つぶんの描画) の範囲を開始する。ビューの順番号を振り、「ビュー全体」と最初の段階 (準備) の行を作る。数の上限や入れ子の深さの上限を超えたら記録しない。
ViewScope::ViewScope(uint64_t resourceInstance, uint64_t resourceEpoch, uint64_t resourceFrame,
    uint64_t sceneGeneration, uint32_t outputId, uint32_t outputGeneration)
{
    if (!HasSelectedFrame()) {
        return;
    }
    auto& state = State();
    {
        std::lock_guard lock(state.mutex);
        auto& capture = *state.capture;
        if (capture.views == MAX_VIEWS || s_context.depth == MAX_REENTRY) {
            Drop(capture);
            return;
        }
        m_previous = s_context;
        s_context.resourceInstance = resourceInstance;
        s_context.resourceEpoch = resourceEpoch;
        s_context.resourceFrame = resourceFrame;
        s_context.sceneGeneration = sceneGeneration;
        s_context.outputId = outputId;
        s_context.outputGeneration = outputGeneration;
        s_context.parentViewOrdinal = m_previous.viewOrdinal;
        s_context.viewOrdinal = ++capture.views;
        ++s_context.depth;
        s_context.phase = Phase::SETUP;
        m_viewRow = NewPhase(capture, Phase::VIEW);
        m_phaseRow = NewPhase(capture, Phase::SETUP);
        ++capture.activeScopes;
        m_active = true;
    }
    m_viewStart = m_phaseStart = ReadStamp();
}

// ビューの ID を設定する。
void ViewScope::SetViewId(uint32_t viewId)
{
    if (m_active) {
        s_context.viewId = viewId;
    }
}
// 段階を切り替える。前の段階の区間を確定し、新しい段階の行を作る。
void ViewScope::SetPhase(Phase phase)
{
    if (!m_active || s_context.phase == phase) {
        return;
    }
    const auto end = ReadStamp();
    EndPhase(m_phaseRow, m_phaseStart, end);
    auto& state = State();
    std::lock_guard lock(state.mutex);
    s_context.phase = phase;
    m_phaseRow = NewPhase(*state.capture, phase);
    m_phaseStart = end;
}

// ビューの範囲を終える。段階とビュー全体の区間を確定し、文脈を元に戻す。
ViewScope::~ViewScope()
{
    if (!m_active) {
        return;
    }
    const auto end = ReadStamp();
    EndPhase(m_phaseRow, m_phaseStart, end);
    EndPhase(m_viewRow, m_viewStart, end);
    auto& state = State();
    std::lock_guard lock(state.mutex);
    --state.capture->activeScopes;
    s_context = m_previous;
}

// 待ちの範囲を開始する。待ちが始まっていれば (initiallyNotReady)、入れ子の深さを数え、時間の計測を始める。
// 入れ子の待ちでは、内側の時間を引いた「その待ち自身の時間 (leaf)」も求められるようにする。
WaitScope::WaitScope(bool initiallyNotReady)
{
    if (!HasSelectedFrame()) {
        return;
    }
    m_cell = CurrentDomain();
    auto& state = State();
    {
        std::lock_guard lock(state.mutex);
        if (m_cell == INVALID_ROW) {
            return;
        }
        auto& capture = *state.capture;
        auto& row = capture.domains[m_cell];
        Add(capture, row.calls, 1);
        if (!initiallyNotReady) {
            return;
        }
        Add(capture, row.notReady, 1);
        m_parent = s_wait;
        m_depth = m_parent ? m_parent->m_depth + 1 : 1;
        if (m_depth > row.maxWaitDepth) {
            row.maxWaitDepth = m_depth;
        }
        if (m_parent) {
            Add(capture, row.reentrantWaits, 1);
        }
        if (m_depth > MAX_REENTRY) {
            Drop(capture);
            row.leafAvailable = false;
            for (auto* parent = m_parent; parent; parent = parent->m_parent) {
                parent->m_leafAvailable = false;
            }
            return;
        }
        ++capture.activeScopes;
    }
    m_start = WallNow();
    m_timed = true;
    s_wait = this;
}

// 待ちの範囲を終える。待った時間を集計し、親の待ちには「内側の時間」として足す。
WaitScope::~WaitScope()
{
    if (!m_timed) {
        return;
    }
    const auto end = WallNow();
    const auto elapsed = end >= m_start ? end - m_start : 0;
    s_wait = m_parent;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    auto& row = capture.domains[m_cell];
    Add(capture, row.inclusive, elapsed);
    m_leafAvailable = m_leafAvailable && elapsed >= m_children;
    row.leafAvailable = row.leafAvailable && m_leafAvailable;
    if (m_leafAvailable) {
        Add(capture, row.leaf, elapsed - m_children);
    }
    else {
        Drop(capture);
    }
    if (m_parent) {
        Add(capture, m_parent->m_children, elapsed);
    }
    --capture.activeScopes;
}

// 待ちの間に、メッセージ処理 (ポンプ) を回した時間を測り始める。待ちの中でなければ何もしない。
PumpScope::PumpScope()
{
    if (!s_wait) {
        return;
    }
    m_cell = s_wait->m_cell;
    m_start = WallNow();
}
// ポンプの回数と時間を、待ちの集計へ足す。
PumpScope::~PumpScope()
{
    if (m_cell == INVALID_ROW) {
        return;
    }
    const auto elapsed = WallNow() - m_start;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    Add(capture, capture.domains[m_cell].pumpCalls, 1);
    Add(capture, capture.domains[m_cell].pump, elapsed);
}

// ミューテックスを取るまでの待ち時間を測り始める (FBZZ_RENDER_CPU_TRACE_MUTEX_TIMING=1 のときだけ)。
AcquireScope::AcquireScope(AcquireKind kind) : m_kind(kind)
{
    if (!HasSelectedFrame()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    if (!state.capture->timeMutex) {
        return;
    }
    m_cell = Domain(*state.capture, s_context);
    if (m_cell != INVALID_ROW) {
        ++state.capture->activeScopes;
        m_start = WallNow();
    }
}
// 取得済みとして記録する。
AcquireScope::~AcquireScope()
{
    Acquired();
}
// 鍵を取れた時点で呼び、待ち時間を集計に足す。
void AcquireScope::Acquired()
{
    if (m_cell == INVALID_ROW) {
        return;
    }
    const auto elapsed = WallNow() - m_start;
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& row = state.capture->domains[m_cell];
    Add(*state.capture, m_kind == AcquireKind::EXECUTION_MUTEX ? row.executionAcquire : row.threadAcquire, elapsed);
    --state.capture->activeScopes;
    m_cell = INVALID_ROW;
}

// 描画スレッドへ渡すパケットを、記録側が提出するときに呼ぶ。パケットの行を作り、数とコマンド数を数える。
void BindPacket(const void* thread, uint64_t serial, uint64_t commands)
{
    if (!HasSelectedFrame()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    const auto domain = Domain(capture, s_context);
    if (domain != INVALID_ROW) {
        Add(capture, capture.domains[domain].counters[static_cast<size_t>(Counter::PACKETS)], 1);
        Add(capture, capture.domains[domain].counters[static_cast<size_t>(Counter::COMMANDS)], commands);
    }
    auto* entry = Register(capture, thread);
    if (!entry) {
        return;
    }
    if (capture.packetCount == capture.packetLimit) {
        Drop(capture);
        entry->pendingPacket = INVALID_ROW;
        return;
    }
    if (entry->pendingPacket != INVALID_ROW && !capture.packets[entry->pendingPacket].complete) {
        Drop(capture);
        return;
    }
    const auto row = capture.packetCount++;
    entry->pendingPacket = row;
    entry->serial = serial;
    auto& packet = capture.packets[row];
    packet.context = s_context;
    packet.context.threadId = entry->id;
    packet.serial = serial;
    packet.commands = commands;
}

// パケットを描画スレッドが受け付けたかを記録する。拒否されたら、その時点で完了とする。
void PacketAccepted(const void* thread, uint64_t serial, bool accepted)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    auto* entry = FindThread(capture, thread);
    if (!entry || entry->serial != serial || entry->pendingPacket == INVALID_ROW) {
        return;
    }
    auto& packet = capture.packets[entry->pendingPacket];
    packet.accepted = accepted;
    if (!accepted) {
        packet.complete = true;
        entry->pendingPacket = INVALID_ROW;
    }
}

// 描画スレッドが、パケットの実行を始める。パケットを作ったときの文脈を、描画スレッド側に引き継いで、実行の時間を測り始める。
PacketScope::PacketScope(const void* thread, uint64_t serial)
{
    if (!IsEnabled()) {
        return;
    }
    auto& state = State();
    {
        std::lock_guard lock(state.mutex);
        auto& capture = *state.capture;
        auto* entry = FindThread(capture, thread);
        if (!entry || entry->serial != serial || entry->pendingPacket == INVALID_ROW) {
            return;
        }
        m_row = entry->pendingPacket;
        m_previous = s_context;
        s_context = capture.packets[m_row].context;
        s_context.worker = true;
        capture.packets[m_row].started = true;
        ++capture.activeWorkers;
    }
    m_start = ReadStamp();
}

// 実行が終わり、パケットの破棄を始めるときに呼ぶ。実行の時間を確定して、破棄の時間を測り始める。
void PacketScope::BeginDestruction()
{
    if (m_row == INVALID_ROW) {
        return;
    }
    const auto end = ReadStamp();
    auto& state = State();
    std::lock_guard lock(state.mutex);
    state.capture->packets[m_row].execute = Difference(m_start, end);
    state.capture->packets[m_row].executeFinished = true;
    m_start = end;
    m_destroying = true;
}
// 破棄が終わったときに呼ぶ。破棄の時間を確定して、パケットを完了とする。
void PacketScope::FinishedDestruction()
{
    if (m_row == INVALID_ROW) {
        return;
    }
    const auto end = ReadStamp();
    auto& state = State();
    std::lock_guard lock(state.mutex);
    auto& capture = *state.capture;
    auto& row = capture.packets[m_row];
    row.destroy = Difference(m_start, end);
    row.complete = m_destroying;
    row.destroyFinished = m_destroying;
    if (!m_destroying) {
        Drop(capture);
    }
    --capture.activeWorkers;
    s_context = m_previous;
    m_finished = true;
}
// 最後まで終わらないうちに破棄された場合は、不完全として記録する。
PacketScope::~PacketScope()
{
    if (m_row == INVALID_ROW || m_finished) {
        return;
    }
    auto& state = State();
    std::lock_guard lock(state.mutex);
    Drop(*state.capture);
    --state.capture->activeWorkers;
    s_context = m_previous;
}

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
