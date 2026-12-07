/// @file    RenderCommandTransport.cpp
/// @brief   コマンド列の記録・パケット化・公開と、描画スレッドの同期・待ち・終了の順序を実装する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderCommandTransport.hpp"
#include <Graphics/Renderer/Diagnostics/RenderCpuTrace.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <array>
#include <cassert>
#include <limits>
#include <memory>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief 記録の由来ごとの診断ラベル。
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
class TransportSynchronousScope final {
public:
    explicit TransportSynchronousScope(bool& active) : m_active(active), m_previous(std::exchange(active, true)) {}
    ~TransportSynchronousScope() { m_active = m_previous; }
private:
    bool& m_active; ///< 旗の実体。
    bool m_previous; ///< 入る前の値。
};

/// @brief 1 パケット分のコマンド列を描画スレッドで実行する入力。破棄も描画スレッドで行い、容量だけを再貸出しする。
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

RenderCommandTransport::RenderCommandTransport()
{
    cpu_trace::InitializeFromEnvironment();
    cpu_trace::RegisterThread(&m_thread);
}

RenderCommandTransport::~RenderCommandTransport() = default;

void RenderCommandTransport::RunSynchronously(const std::function<void()>& operation, std::source_location caller)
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

void RenderCommandTransport::Record(std::function<void()> command, bool cpuShadowTransfer,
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
            // Count only the first opaque entry in this pending vector; labels classify diagnostics, never eligibility.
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

void RenderCommandTransport::RecordBufferStatePreserving(std::function<void()> command, OpaqueQueueOrigin origin)
{
    Record(std::move(command), false, origin, VertexBufferAccess::PRESERVING);
}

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
    m_cpuFrameOpen = true;
}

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
        // Keep the queue locked through the idle witness; in-flight work, input destruction and reserved submissions retain the full pump/drain path.
        std::lock_guard commandsLock(m_commandsMutex);
        if (m_commands.empty() && m_thread.TryIsIdle()) {
            return;
        }
    }
    Flush();
}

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
    {
        std::lock_guard lock(m_commandsMutex);
        submit = std::exchange(m_cpuFrameOpen, false);
    }
    if (submit) {
        SubmitCommands();
    }
}

void RenderCommandTransport::PublishPendingCommands()
{
    if (IsRenderThread()) {
        return;
    }
    bool frameOpen = false;
    {
        std::lock_guard lock(m_commandsMutex);
        frameOpen = m_cpuFrameOpen;
    }
    // Publish at the original dispatch boundary so removing the receipt does not postpone the frame's native work until EndFrame.
    if (frameOpen) {
        SubmitCommands();
    }
}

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

bool RenderCommandTransport::RecordFrameTail(std::function<void()> operation)
{
    if (IsRenderThread()) {
        return false;
    }
    std::lock_guard lock(m_commandsMutex);
    if (!m_cpuFrameOpen) {
        return false;
    }
    m_frameTailOperations.push_back(std::move(operation));
    return true;
}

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
    // Commit before publication because the worker may finish immediately after notification.
    m_submissionSerial = serial;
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

void RenderCommandTransport::ExecuteAndWait(std::function<void()> operation)
{
    WaitForSubmissionSlot();
    std::vector<std::function<void()>> commands;
    {
        std::lock_guard lock(m_commandsMutex);
        commands = std::move(m_commands);
        m_commands = m_commandStorage.Acquire();
        m_resourceUpdatesOnly = true;
        m_pendingBufferMutation = false;
    }
    commands.push_back(std::move(operation));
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

bool RenderCommandTransport::SubmitCommands()
{
    cpu_trace::AcquireScope traceAcquire(cpu_trace::AcquireKind::EXECUTION_MUTEX);
    const auto timelineMutex = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::EXECUTION_MUTEX);
    std::lock_guard executionLock(m_executionMutex);
    profiler::frame_timeline::End(timelineMutex);
    traceAcquire.Acquired();
    WaitForSubmissionSlot();
    std::vector<std::function<void()>> commands;
    bool mayMutateBuffers = false;
    {
        std::lock_guard lock(m_commandsMutex);
        if (m_commands.empty()) {
            cpu_trace::Count(cpu_trace::Counter::EMPTY_SUBMIT);
            return false;
        }
        commands = std::move(m_commands);
        m_commands = m_commandStorage.Acquire();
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
    const bool accepted = m_thread.Submit(serial, std::make_unique<RenderCommands>(std::move(commands), m_commandStorage));
    cpu_trace::PacketAccepted(&m_thread, serial, accepted);
    assert(accepted);
    return accepted;
}

void RenderCommandTransport::WaitForSubmissionSlot()
{
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::SubmitCommandsBackpressure");
    const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::SLOT);
    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = m_submissionSerial;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_SLOT, context);
    m_thread.WaitIdle();
}

void RenderCommandTransport::Flush()
{
    FBZZ_PROFILE_SCOPE("ThreadedRenderer::Flush");
    while (SubmitCommands()) {
        const cpu_trace::WaitKindScope traceWait(cpu_trace::WaitKind::DRAIN);
        auto context = profiler::frame_timeline::CurrentContext();
        context.targetSerial = m_submissionSerial;
        const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::WAIT_DRAIN, context);
        m_thread.WaitIdle();
    }
}

} // namespace fbzz::renderer
