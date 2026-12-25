/// @file    RenderCpuTrace.cpp
/// @brief   有効にしたときだけ、描画スレッドの待ち時間・OS 上の CPU 実行時間・ワーカーの処理単位を分けて CSV に記録する (件数に上限あり)。
/// @author  Hasegawa Jin
/// @date    2026-10-13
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

// いま実行中のスレッドが待ち計測の範囲 (WaitScope) の中にいるなら、その最内の範囲。入れ子の親子をたどるのに使う。
thread_local WaitScope* s_wait = nullptr;

/// @brief 渡してまだ記録が終わっていないパケットを、番号から探す。無ければ nullptr。
PendingPacket* FindPending(ThreadEntry& entry, uint64_t serial)
{
    for (auto& pending : entry.pending) {
        if (pending.row != INVALID_ROW && pending.serial == serial) {
            return &pending;
        }
    }
    return nullptr;
}

/// @brief 次のパケットを覚える場所を返す。空きか、記録が終わったパケットの場所を使う。無ければ nullptr。
PendingPacket* AcquirePending(const Capture& capture, ThreadEntry& entry)
{
    for (auto& pending : entry.pending) {
        if (pending.row == INVALID_ROW || capture.packets[pending.row].complete) {
            return &pending;
        }
    }
    return nullptr;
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
    auto* pending = AcquirePending(capture, *entry);
    if (capture.packetCount == capture.packetLimit || !pending) {
        Drop(capture);
        return;
    }
    const auto row = capture.packetCount++;
    *pending = {serial, row};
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
    auto* pending = entry ? FindPending(*entry, serial) : nullptr;
    if (!pending) {
        return;
    }
    auto& packet = capture.packets[pending->row];
    packet.accepted = accepted;
    if (!accepted) {
        packet.complete = true;
        *pending = {};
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
        const auto* pending = entry ? FindPending(*entry, serial) : nullptr;
        if (!pending) {
            return;
        }
        m_row = pending->row;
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

} // namespace fbzz::renderer::cpu_trace
