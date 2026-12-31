/// @file    RenderCpuTraceState.cpp
/// @brief   描画 CPU 計測の記録の表 (スレッド・領域・段階・呼び出し元) の操作と、時計 (壁時計・CPU 時間・サイクル数) の読み取り。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderCpuTraceInternal.hpp"

#include <Core/Util/FileIO.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Core/Util/EnvironmentVariable.hpp>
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

namespace fbzz::renderer::cpu_trace::trace_detail {

Global& State()
{
    static Global state;
    return state;
}

thread_local Context s_context{};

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

namespace {

// いまのスレッドを区別する番号。
uint64_t CurrentThreadIdentity()
{
#if defined(_WIN32)
    return GetCurrentThreadId();
#else
    return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
#endif
}

} // namespace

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

namespace {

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

} // namespace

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
    const auto* value = util::ReadEnvironmentVariable(name);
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

} // namespace fbzz::renderer::cpu_trace::trace_detail
