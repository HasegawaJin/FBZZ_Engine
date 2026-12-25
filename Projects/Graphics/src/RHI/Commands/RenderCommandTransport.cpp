/// @file    RenderCommandTransport.cpp
/// @brief   コマンド列の記録・パケット化・公開と、描画スレッドの同期・待ち・終了の順序を実装する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderCommandTransport.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <array>
#include <cassert>
#include <chrono>
#include <limits>
#include <memory>
#include <utility>

namespace fbzz::renderer {
namespace {

constexpr std::chrono::milliseconds WAIT_PUMP_INTERVAL{1}; ///< 待っている間に、ポンプを呼ぶ間隔。

/// @brief 記録の由来ごとの診断ラベル。
// 命令列に積まれた「リソース更新以外の命令」の由来ごとに付ける診断ラベル。計測ツールで、どの種類の命令が早期送信を妨げたかを見分けるために使う。
struct OpaqueQueueLabels {
    const char* atFront; ///< 未送信列の先頭に積むときのラベル。
    const char* afterPending; ///< 未送信列の途中へ積むときのラベル。
};
constexpr std::array<OpaqueQueueLabels, 5> OPAQUE_QUEUE_LABELS{{
    {"OpaqueQueue::Other::AtFront", "OpaqueQueue::Other::AfterPending"},
    {"OpaqueQueue::ResourceUpdate::AtFront", "OpaqueQueue::ResourceUpdate::AfterPending"},
    {"OpaqueQueue::ImGuiGpuPrepare::AtFront", "OpaqueQueue::ImGuiGpuPrepare::AfterPending"},
    {"OpaqueQueue::BeginFrame::AtFront", "OpaqueQueue::BeginFrame::AfterPending"},
    {"OpaqueQueue::GpuProfiler::AtFront", "OpaqueQueue::GpuProfiler::AfterPending"}}};

/// @brief 同期処理の実行中を示す旗を、スコープの間だけ立てる。入れ子では元の値へ戻す。
// 同期処理 (描画スレッドの完了を待つ処理) の最中だけ、旗を立てる。同期の中から早期送信などが呼ばれたときに、再入を見分けられる。
class TransportSynchronousScope final {
public:
    explicit TransportSynchronousScope(bool& active) : m_active(active), m_previous(std::exchange(active, true)) {}
    ~TransportSynchronousScope() { m_active = m_previous; }

private:
    bool& m_active; ///< 旗の実体。
    bool m_previous; ///< 入る前の値。
};

/// @brief 1 パケット分のコマンド列を描画スレッドで実行する入力。破棄も描画スレッドで行い、容量だけを再貸出しする。
// 1 パケット (まとまって描画スレッドへ渡す命令の束) を表す。描画スレッドで順に実行され、破棄も描画スレッドで行う。
// 空になった命令列のメモリ (容量) だけを、次の記録で使い回せるよう返す。
class RenderCommands final : public IRenderFrame {
public:
    RenderCommands(CommandList commands, CommandStoragePool& storage) : m_commands(std::move(commands)), m_storage(storage) {}
    ~RenderCommands() override
    {
        // 資源 owner と任意 capture は worker で破棄し、空の capacity だけを再貸出しする。
        m_commands.clear();
        m_storage.Recycle(std::move(m_commands));
    }
    void Execute() override
    {
        for (auto& command : m_commands) {
            command();
        }
    }
private:
    CommandList m_commands; ///< このパケットのコマンド列。描画スレッドが実行し破棄する。
    CommandStoragePool& m_storage; ///< 破棄後に空の容量を返す先。
};

} // namespace

// 命令の受け渡し役を作る。CPU 時間の計測 (cpu_trace) を環境変数の設定から初期化し、描画スレッドを計測に登録する。
RenderCommandTransport::RenderCommandTransport()
{
    cpu_trace::InitializeFromEnvironment();
    cpu_trace::RegisterThread(&m_thread);
}

RenderCommandTransport::~RenderCommandTransport() = default;

// 処理を描画スレッドで実行し、終わるまで待つ。描画スレッド自身から呼ばれたら、その場で実行する。
// 待つ前に、積まれていた命令もすべて一緒に流して順序を保つ。待ち時間を計測に記録し、原因となった呼び出し元の名前も残す。
void RenderCommandTransport::RunSynchronously(util::FunctionRef<void()> operation, std::source_location caller)
{
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    if (IsRenderThread()) {
        operation();
        return;
    }
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::UNKNOWN, caller.function_name(), true);
    cpu_trace::Count(cpu_trace::Counter::SYNC);
    // 同期 API の要求元を別 scope に残し、同名の packet 完了待ちから原因の操作を辿れるようにする。
    const profiler::ProfileScope callerScope(profiler::ProfilerMarker(caller.function_name(), "Render synchronization"));
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::Sync");
    cpu_trace::AcquireScope traceAcquire(cpu_trace::AcquireKind::EXECUTION_MUTEX);
    const auto timelineMutex = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::EXECUTION_MUTEX);
    std::lock_guard executionLock(m_executionMutex);
    profiler::frame_timeline::End(timelineMutex);
    traceAcquire.Acquired();
    const TransportSynchronousScope synchronousScope(m_synchronousActive);
    ExecuteAndWait(operation);
}

// 命令を描画スレッドの命令列に積む。描画スレッド自身ならその場で実行する。
// CPU フレームが開いていなければ積んでも流れていかないので、同期実行に切り替える。
// 「リソース更新だけか」「頂点バッファーを書き換えうるか」を記録し、早期送信の可否の判断に使う。
void RenderCommandTransport::RecordCommand(RenderCommand command, bool cpuShadowTransfer,
    OpaqueQueueOrigin opaqueOrigin, VertexBufferAccess bufferAccess)
{
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    if (IsRenderThread()) {
        command();
        return;
    }
    {
        std::lock_guard lock(m_commandsMutex);
        if (m_cpuFrameOpen) {
            // 未送信の列の中で、最初の「リソース更新だけではない」命令だけを計測に記録する。ラベルは診断用の分類で、早期送信の可否には影響しない。
            if (!cpuShadowTransfer && m_resourceUpdatesOnly && cpu_trace::HasSelectedFrame()) {
                const auto& labels = OPAQUE_QUEUE_LABELS[static_cast<size_t>(opaqueOrigin)];
                const cpu_trace::SourceScope traceOpaque(cpu_trace::Source::UNKNOWN,
                    m_commands.empty() ? labels.atFront : labels.afterPending);
            }
            m_resourceUpdatesOnly &= cpuShadowTransfer;
            m_pendingBufferMutation |= bufferAccess == VertexBufferAccess::UNKNOWN;
            m_commands.push_back(std::move(command));
            return;
        }
    }
    Sync(std::move(command));
}

// CPU 側 1 フレームの記録を始める。前フレームの命令が残っていないことを確かめ、状態を初期化する。
void RenderCommandTransport::BeginCpuFrame(uint64_t serial)
{
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    cpu_trace::BeginFrame(&m_thread, serial);
    std::lock_guard lock(m_commandsMutex);
    assert(!m_cpuFrameOpen && m_commands.empty() && m_frameTailOperations.empty());
    m_resourceUpdatesOnly = true;
    m_pendingBufferMutation = false;
    m_skinningReadAheadSerial = 0;
    m_applicationSerial = serial;
    m_framePacketSent = false;
    m_cpuFrameOpen = true;
}

// 積んだ命令をすべて描画スレッドへ流し、実行が終わるまで待つ。すでに何も無ければ待たずに戻る。
void RenderCommandTransport::WaitForCpuFrame()
{
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    if (IsRenderThread()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::WaitForCpuFrame");
    cpu_trace::Count(cpu_trace::Counter::CPU_FRAME_WAIT);
    cpu_trace::AcquireScope traceAcquire(cpu_trace::AcquireKind::EXECUTION_MUTEX);
    const auto timelineMutex = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::EXECUTION_MUTEX);
    std::lock_guard executionLock(m_executionMutex);
    profiler::frame_timeline::End(timelineMutex);
    traceAcquire.Acquired();
    const TransportSynchronousScope synchronousScope(m_synchronousActive);
    {
        // 「列が空かつ描画スレッドが待機中」の確認が済むまで、列をロックし続ける。実行中の処理・入力の破棄・予約済みの提出がある場合は、通常の待ち (ポンプ・排出) の経路に進む。
        std::lock_guard commandsLock(m_commandsMutex);
        if (m_commands.empty() && m_thread.TryIsIdle()) {
            return;
        }
    }
    Flush();
}

// 記録中のフレームを取りやめ、積んだ命令を捨てる。
void RenderCommandTransport::CancelCpuFrame()
{
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(m_commandsMutex);
    m_commands.clear();
    m_frameTailOperations.clear();
    m_resourceUpdatesOnly = true;
    m_pendingBufferMutation = false;
    m_cpuFrameOpen = false;
}

/// @brief フレーム末尾用の命令 (結果を待たない処理) を列に移し、フレーム終了の命令を積んで、まとめて描画スレッドへ送る。
/// @note 前のフレームは終わるまで待つ。同じフレームの途中で渡した分だけが処理中なら、待たずに後ろへ並べる。
void RenderCommandTransport::EndCpuFrame(std::function<void()> frameEnd)
{
    {
        std::lock_guard lock(m_commandsMutex);
        // 結果が不要な処理はここまで、通常パスが行う同期・早期提出の対象にしない。
        for (auto& operation : m_frameTailOperations) {
            m_commands.push_back(std::move(operation));
        }
        if (!m_frameTailOperations.empty()) {
            m_resourceUpdatesOnly = false;
            m_pendingBufferMutation = true;
            m_frameTailOperations.clear();
        }
    }
    Record(std::move(frameEnd));
    bool submit = false;
    auto order = PacketOrder::AFTER_COMPLETION;
    {
        std::lock_guard lock(m_commandsMutex);
        submit = std::exchange(m_cpuFrameOpen, false);
        if (m_framePacketSent) {
            order = PacketOrder::BEHIND_SAME_FRAME;
        }
    }
    if (submit) {
        SubmitCommands(order);
        WaitForFrameBegin();
    }
}

/// @brief フレームの開始処理を積む。終わったら番号を記録して、EndCpuFrame の待ちを解く。
void RenderCommandTransport::RecordFrameBegin(std::function<void()> frameBegin)
{
    RecordBufferStatePreserving([this, serial = ++m_frameBeginSerial, begin = std::move(frameBegin)] {
        begin();
        {
            const std::lock_guard lock(m_frameBeginMutex);
            m_begunSerial = serial;
        }
        m_frameBegun.notify_all();
    }, OpaqueQueueOrigin::BEGIN_FRAME);
}

/// @brief 積んだ開始処理が、描画スレッドで終わるまで待つ。終わっていれば、何もせずに戻る。
/// @note GPU が追い付かないと、開始処理は GPU が前のフレームを描き終えるのを待つ。ここで待たずに次の更新へ進むと、
/// 更新で決めた位置と入力が列で待たされ、絵ができるまでの時間が延びて、フレームごとにばらつく。
void RenderCommandTransport::WaitForFrameBegin()
{
    const auto begun = [this] { return m_begunSerial >= m_frameBeginSerial; };
    std::unique_lock lock(m_frameBeginMutex);
    if (begun()) {
        return;
    }
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::WaitForFrameBegin");
    const cpu_trace::WaitKindScope traceKind(cpu_trace::WaitKind::SLOT);
    const cpu_trace::WaitScope traceWait(cpu_trace::HasSelectedFrame());
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_SLOT);
    while (!m_frameBegun.wait_for(lock, WAIT_PUMP_INTERVAL, begun)) {
        // ポンプは描画へ再入し得るので、鍵を放してから呼ぶ。
        lock.unlock();
        // 取り消したフレームの開始処理は、実行されない。渡した分がすべて終わっていれば、待つ相手はもういない。
        if (m_thread.IsIdle()) {
            return;
        }
        if (m_waitPump) {
            const cpu_trace::PumpScope tracePump;
            const profiler::frame_timeline::Scope timelinePump(profiler::frame_timeline::Event::WAIT_PUMP);
            m_waitPump();
        }
        lock.lock();
    }
}

/// @brief 記録中のフレームがあり、描画スレッドが空いていれば、いまある命令を区切りとして渡す。
/// @note native の処理を EndFrame より早く始めるため。
void RenderCommandTransport::PublishPendingCommands()
{
    if (IsRenderThread()) {
        return;
    }
    // ほかのスレッドが同期の途中なら待たない。残した命令は、その同期か次の送信が運ぶ。
    const std::unique_lock executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return;
    }
    {
        std::lock_guard lock(m_commandsMutex);
        if (!m_cpuFrameOpen) {
            return;
        }
    }
    // 後ろへ並べられる 1 個はフレームの終わりに使うので、前のパケットの処理中は渡さない。ここで待つとゲームの更新が止まるため、列に残して戻る。
    if (m_thread.IsIdle()) {
        SubmitCommands(PacketOrder::AFTER_COMPLETION);
    }
}

/// @brief 描画スレッドが止まっている間に、記録側のスレッドで処理を実行する。
/// @note 送信の順序を守る鍵を持ち続けるので、処理の間に新しいパケットは渡らない。
void RenderCommandTransport::RunWhileWorkerIsIdle(util::FunctionRef<void()> operation)
{
    assert(!IsRenderThread());
    const std::lock_guard executionLock(m_executionMutex);
    const TransportSynchronousScope synchronousScope(m_synchronousActive);
    // 空いていれば待ちの計測も残さない。処理中なら、渡し済みの分だけが終わるのを待つ。
    if (!m_thread.IsIdle()) {
        WaitForSubmissionSlot();
    }
    // 処理は、記録側が控えているバッファーの状態を変えうる。前に読んだ値を使い回させない。
    m_bufferReadRevision.fetch_add(1, std::memory_order_relaxed);
    operation();
}

/// @brief 渡したパケットがすべて終わっているかを、待たずに答える。
bool RenderCommandTransport::IsWorkerIdle()
{
    return m_thread.IsIdle();
}

// 描画スレッドを停止する。一度だけ実行する。
void RenderCommandTransport::Shutdown(std::function<void()> workerTeardown)
{
    if (m_shutdown) {
        return;
    }
    // 未送信のコマンドを流し切ってから、実デバイスの終了処理を描画スレッドで行い、スレッドを止める。
    WaitForCpuFrame();
    Sync(std::move(workerTeardown));
    m_thread.Stop();
    (void)cpu_trace::WriteCsvAfterStop();
    m_shutdown = true;
}


// 描画スレッドが待機中で、未送信の命令もないとき、その時点の提出番号と更新番号を取得する。
// 呼び出しが記録側のスレッドで、鍵が取れ、同期処理中でないときだけ成功する。バッファー読み取りの再利用判断に使う。
bool RenderCommandTransport::TryObserveIdleReadBoundary(uint64_t& submission, uint64_t& revision)
{
    if (std::this_thread::get_id() != m_producerThread || IsRenderThread()) {
        return false;
    }
    std::unique_lock executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock() || m_synchronousActive || m_shutdown) {
        return false;
    }
    std::unique_lock commandsLock(m_commandsMutex, std::try_to_lock);
    if (!commandsLock.owns_lock() || !m_commands.empty() || !m_thread.TryIsIdle()) {
        return false;
    }
    submission = m_submissionSerial;
    revision = m_bufferReadRevision.load(std::memory_order_relaxed);
    return true;
}

// 頂点バッファーを書き換えうる命令がすべて完了しているときだけ、read を実行する。
// 実行の前後で更新番号が同じなら、読んでいる間に状態が変わっていないと言える。条件を満たさなければ false。
bool RenderCommandTransport::TryWithStableBufferStates(void (*read)(void*), void* context)
{
    if (std::this_thread::get_id() != m_producerThread) {
        return false;
    }
    std::unique_lock executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock() || m_synchronousActive || m_shutdown) {
        return false;
    }
    uint64_t revision = 0;
    {
        std::unique_lock commandsLock(m_commandsMutex, std::try_to_lock);
        if (!commandsLock.owns_lock() || m_pendingBufferMutation) {
            return false;
        }
        revision = m_bufferReadRevision.load(std::memory_order_relaxed);
    }
    if (m_bufferMutationSerial != 0 && !m_thread.TryHasCompleted(m_bufferMutationSerial)) {
        return false;
    }
    // 頂点バッファーを更新できるパケットは完了済み。実値を読む間も新しいパケットの送信を防ぐ。
    read(context);
    std::unique_lock commandsLock(m_commandsMutex, std::try_to_lock);
    return commandsLock.owns_lock() && !m_pendingBufferMutation
        && m_bufferReadRevision.load(std::memory_order_relaxed) == revision;
}

// フレームの終わりにまとめて実行したい処理 (結果が要らないもの) を溜める。フレームが開いていなければ false。
bool RenderCommandTransport::RecordFrameTail(std::function<void()> operation)
{
    if (IsRenderThread()) {
        return false;
    }
    std::lock_guard lock(m_commandsMutex);
    if (!m_cpuFrameOpen) {
        return false;
    }
    m_frameTailOperations.push_back(RenderCommand(m_commandStorage.Blocks(), std::move(operation)));
    return true;
}

// 溜まっている命令を、待たずに早めに描画スレッドへ送ってみる (早期送信)。結果を種類で返す。
// 鍵が取れない・描画スレッドが忙しい・リソース更新以外が混じっている (通常の早期送信のとき)・番号が尽きた、などは送らない。
// スキニング先読みのときは、1 フレームに 1 回だけ、記録側のスレッドからだけ送れる。
ResourceSubmitOutcome RenderCommandTransport::TrySubmitPendingCommands(EarlySubmitKind kind)
{
    const bool skinning = kind == EarlySubmitKind::SKINNING_READ_AHEAD;
    if (IsRenderThread() || (skinning && std::this_thread::get_id() != m_producerThread)) {
        return ResourceSubmitOutcome::WORKER;
    }
    std::unique_lock executionLock(m_executionMutex, std::try_to_lock);
    if (!executionLock.owns_lock()) {
        return ResourceSubmitOutcome::BUSY;
    }
    if (m_synchronousActive) {
        return ResourceSubmitOutcome::REENTRY;
    }
    std::unique_lock commandsLock(m_commandsMutex, std::try_to_lock);
    if (!commandsLock.owns_lock()) {
        return ResourceSubmitOutcome::BUSY;
    }
    if (m_shutdown || !m_cpuFrameOpen || m_commands.empty()) {
        return ResourceSubmitOutcome::NO_QUEUED;
    }
    if (skinning && m_skinningReadAheadSerial != 0) {
        return ResourceSubmitOutcome::NO_QUEUED;
    }
    if (!skinning && !m_resourceUpdatesOnly) {
        return ResourceSubmitOutcome::MIXED;
    }
    if (m_submissionSerial == std::numeric_limits<uint64_t>::max()) {
        return ResourceSubmitOutcome::SERIAL_EXHAUSTED;
    }
    // 描画スレッドへ渡す権利 (予約) を先に取る。取れなければ忙しいので諦める。取れてから、命令列を包んで渡す。
    const uint64_t serial = m_submissionSerial + 1;
    auto reservation = m_thread.TryReserveSubmission(serial);
    if (!reservation.IsValid()) {
        return ResourceSubmitOutcome::BUSY;
    }
    const auto commandCount = m_commands.size();
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.submissionSerial = serial;
    profiler::frame_timeline::Mark(profiler::frame_timeline::Event::PACKET_SUBMIT, timelineContext, commandCount);
    auto frame = std::make_unique<RenderCommands>(std::move(m_commands), m_commandStorage);
    m_commands = m_commandStorage.Acquire();
    cpu_trace::BindPacket(&m_thread, serial, commandCount);
    // 通知の直後に描画スレッドが終わることがあるので、番号などの状態は公開より前に確定させる。
    m_submissionSerial = serial;
    m_framePacketSent = m_cpuFrameOpen;
    m_resourceUpdatesOnly = true;
    if (std::exchange(m_pendingBufferMutation, false)) {
        m_bufferMutationSerial = serial;
    }
    if (skinning) {
        m_skinningReadAheadSerial = serial;
    }
    const bool accepted = reservation.Publish(std::move(frame));
    assert(accepted);
    cpu_trace::PacketAccepted(&m_thread, serial, accepted);
    return ResourceSubmitOutcome::SUCCESS;
}

// 積まれた命令の最後に operation を足して送り、それが終わるまで待つ。描画スレッドが前のパケットを終えるのを待ってから送る。
void RenderCommandTransport::ExecuteAndWait(util::FunctionRef<void()> operation)
{
    WaitForSubmissionSlot();
    CommandList commands;
    {
        std::lock_guard lock(m_commandsMutex);
        commands = std::move(m_commands);
        m_commands = m_commandStorage.Acquire();
        m_framePacketSent = m_cpuFrameOpen;
        m_resourceUpdatesOnly = true;
        m_pendingBufferMutation = false;
    }
    // 完了を待ってから戻るので、呼び出し元の処理は借りるだけでよい (std::function の複製をしない)。
    commands.push_back(RenderCommand(m_commandStorage.Blocks(), [operation] { operation(); }));
    const auto serial = ++m_submissionSerial;
    m_bufferMutationSerial = serial;
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.submissionSerial = serial;
    timelineContext.targetSerial = serial;
    const profiler::frame_timeline::ContextScope timelineOrigin(timelineContext);
    profiler::frame_timeline::Mark(profiler::frame_timeline::Event::PACKET_SUBMIT, {}, commands.size());
    cpu_trace::BindPacket(&m_thread, serial, commands.size());
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::SubmitPacket");
    bool accepted = false;
    {
        FBZZ_PROFILE_SCOPE("ThreadedRenderer::PacketAcceptance");
        const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::ACCEPTANCE);
        const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_ACCEPTANCE);
        accepted = m_thread.Submit(serial, std::make_unique<RenderCommands>(std::move(commands), m_commandStorage));
    }
    cpu_trace::PacketAccepted(&m_thread, serial, accepted);
    assert(accepted);
    if (accepted) {
        FBZZ_PROFILE_SCOPE("ThreadedRenderer::PacketCompletionWait");
        const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::COMPLETION);
        const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_COMPLETION);
        const bool completed = m_thread.WaitUntilCompleted(serial);
        assert(completed);
        (void)completed;
    }
}

/// @brief 積まれた命令を 1 パケットにして描画スレッドへ送る。空なら何もせず false。
/// @note 前のパケットが実行中なら、終わるまで待ってから送る (命令が無制限に溜まらないようにするため)。
/// @note order が BEHIND_SAME_FRAME なら待たない。同じフレームの前のパケットは空いた描画スレッドへ渡したものなので、未完了はそれと今回の 2 個で済む。
bool RenderCommandTransport::SubmitCommands(PacketOrder order)
{
    cpu_trace::AcquireScope traceAcquire(cpu_trace::AcquireKind::EXECUTION_MUTEX);
    const auto timelineMutex = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::EXECUTION_MUTEX);
    std::lock_guard executionLock(m_executionMutex);
    profiler::frame_timeline::End(timelineMutex);
    traceAcquire.Acquired();
    const bool followUp = order == PacketOrder::BEHIND_SAME_FRAME;
    if (!followUp) {
        WaitForSubmissionSlot();
    }
    CommandList commands;
    bool mayMutateBuffers = false;
    {
        std::lock_guard lock(m_commandsMutex);
        if (m_commands.empty()) {
            cpu_trace::Count(cpu_trace::Counter::EMPTY_SUBMIT);
            return false;
        }
        commands = std::move(m_commands);
        m_commands = m_commandStorage.Acquire();
        m_framePacketSent = m_cpuFrameOpen;
        m_resourceUpdatesOnly = true;
        mayMutateBuffers = std::exchange(m_pendingBufferMutation, false);
    }
    const auto serial = ++m_submissionSerial;
    if (mayMutateBuffers) {
        m_bufferMutationSerial = serial;
    }
    auto timelineContext = profiler::frame_timeline::CurrentContext();
    timelineContext.submissionSerial = serial;
    timelineContext.targetSerial = serial;
    const profiler::frame_timeline::ContextScope timelineOrigin(timelineContext);
    profiler::frame_timeline::Mark(profiler::frame_timeline::Event::PACKET_SUBMIT, {}, commands.size());
    cpu_trace::BindPacket(&m_thread, serial, commands.size());
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::SubmitPacket");
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::PacketAcceptance");
    const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::ACCEPTANCE);
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_ACCEPTANCE);
    auto packet = std::make_unique<RenderCommands>(std::move(commands), m_commandStorage);
    const bool accepted = followUp
        ? m_thread.SubmitFollowUp(serial, std::move(packet))
        : m_thread.Submit(serial, std::move(packet));
    cpu_trace::PacketAccepted(&m_thread, serial, accepted);
    assert(accepted);
    return accepted;
}

// 描画スレッドが前のパケットを終えるまで待つ (バックプレッシャー: 受け取り側が遅いとき、送る側も待たせる仕組み)。
void RenderCommandTransport::WaitForSubmissionSlot()
{
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::SubmitCommandsBackpressure");
    const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::SLOT);
    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = m_submissionSerial;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_SLOT, context);
    m_thread.WaitIdle();
}

// 積まれた命令がなくなるまで、送って完了を待つことを繰り返す。
void RenderCommandTransport::Flush()
{
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::Flush");
    while (SubmitCommands(PacketOrder::AFTER_COMPLETION)) {
        const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::DRAIN);
        auto context = profiler::frame_timeline::CurrentContext();
        context.targetSerial = m_submissionSerial;
        const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_DRAIN, context);
        m_thread.WaitIdle();
    }
}

} // namespace fbzz::renderer
