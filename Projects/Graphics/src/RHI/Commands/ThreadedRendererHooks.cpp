/// @file    ThreadedRendererHooks.cpp
/// @brief   IRenderer から ThreadedRenderer を引き、他モジュールの記録・同期・早期送信のフックを描画スレッド付きの窓口へ渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ThreadedRendererHooks.hpp"
#include "../Materials/MaterialTransferPayload.hpp"
#include "../Resources/Buffers/BufferStateReadScope.hpp"
#include "../Geometry/PreparedSkinningBackend.hpp"
#include "GpuCullDrawQueue.hpp"
#include "NativeCommandExecution.hpp"
#include "QueuedComputeComposite.hpp"
#include "RenderCommandTransport.hpp"
#include "RenderFacadeRegistry.hpp"
#include "ThreadedRenderer.hpp"
#include <Graphics/RHI/Diagnostics/RenderCpuTrace.hpp>
#include <Graphics/RHI/Geometry/SkinningPolicy.hpp>
#include <Graphics/RHI/RendererFactory.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @note Classification is private to this Graphics DLL; a consumed token cannot classify reentrant closures.
thread_local IRenderer* s_cpuShadowTransfer = nullptr;
thread_local IRenderer* s_bufferStatePreservingTransfer = nullptr;
thread_local bool s_resourceSubmitActive = false;

constexpr std::array<const char*, 8> RESOURCE_SUBMIT_LABELS{
    "AsyncResourceSubmit::Unknown", "AsyncResourceSubmit::Success", "AsyncResourceSubmit::Mixed",
    "AsyncResourceSubmit::Reentry", "AsyncResourceSubmit::NoQueued", "AsyncResourceSubmit::Worker",
    "AsyncResourceSubmit::SerialExhausted", "AsyncResourceSubmit::Busy"};

/// @brief 早期送信・観測の再入を防ぐ旗を、スコープの間だけ立てる。入れ子では元の値へ戻す。
class ResourceSubmitScope final {
public:
    explicit ResourceSubmitScope(bool& active) : m_active(active), m_previous(std::exchange(active, true)) {}
    ~ResourceSubmitScope() { m_active = m_previous; }

private:
    bool& m_active; ///< 旗の実体。
    bool m_previous; ///< 入る前の値。
};

} // namespace

bool threaded_renderer_hooks::ConsumeCpuShadowTransfer(const IRenderer& renderer)
{
    return std::exchange(s_cpuShadowTransfer, nullptr) == &renderer;
}

bool threaded_renderer_hooks::ConsumeBufferStatePreservingTransfer(const IRenderer& renderer)
{
    return std::exchange(s_bufferStatePreservingTransfer, nullptr) == &renderer;
}

void gpu_cull_detail::SubmitCullDraw(IRenderContext& renderer, ResourceManager& resources,
    const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback, const ComputeCall* setup)
{
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->CullDraw(compute, indirect, fallback, resources, setup);
        return;
    }
    native_command_execution::CullDraw(renderer, resources, compute, indirect, fallback, setup);
}

void gpu_cull_detail::TryDispatchSequence(IRenderContext& renderer, ResourceManager& resources,
    std::span<const ComputeCall> calls, std::span<uint8_t> receipts, bool stopOnFailure)
{
    if (calls.size() != receipts.size()) {
        std::fill(receipts.begin(), receipts.end(), uint8_t{0});
        return;
    }
    if (calls.empty()) {
        return;
    }
    if (auto* owner = RenderFacadeRegistry::Find(renderer)) {
        owner->TryDispatchSequence(calls, receipts, resources, stopOnFailure);
    }
    else {
        native_command_execution::DispatchSequence(renderer, resources, calls, receipts, stopOnFailure);
    }
}

void compute_composite_detail::Submit(IRenderContext& renderer, ResourceManager& resources,
    const ComputeCall& compute, ResourceHandle<RenderTargetTag> target, const DrawCall& composite)
{
    auto* owner = RenderFacadeRegistry::Find(renderer);
    if (owner) {
        owner->ComputeComposite(compute, target, composite, resources);
    }
    else if (renderer.TryDispatch(compute, resources)) {
        renderer.SetRenderTarget(target, resources);
        renderer.Submit(composite, resources);
    }
}

bool material_transfer_detail::IsRegisteredOwnedTransferProducer(IRenderer& renderer)
{
    // Optional submit holds this same registry through allocations; nested queries must fail before self try_lock.
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    return !lookup.owner->Transport().IsRenderThread();
}

bool buffer_state_detail::TryObserveIdleReadBoundary(IRenderContext& renderer, uint64_t& submission, uint64_t& revision)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    return lookup.owner->Transport().TryObserveIdleReadBoundary(submission, revision);
}

bool buffer_state_detail::TryWithStableBufferStates(IRenderContext& renderer, void (*read)(void*), void* context)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope queryScope(s_resourceSubmitActive);
    auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    // read は登録簿のミューテックスを保持したまま呼ばない。
    auto* owner = lookup.owner;
    lookup.lock.unlock();
    return owner->Transport().TryWithStableBufferStates(read, context);
}

buffer_state_detail::BufferStatePreservingTransferScope::BufferStatePreservingTransferScope(IRenderer& renderer) noexcept
    : m_previous(std::exchange(s_bufferStatePreservingTransfer, &renderer)) {}

buffer_state_detail::BufferStatePreservingTransferScope::~BufferStatePreservingTransferScope()
{
    s_bufferStatePreservingTransfer = m_previous;
}

std::unique_ptr<prepared_skinning_detail::NativeWork> prepared_skinning_detail::PrepareViaFacade(
    IRenderer& facade, ResourceManager& resources, ResourceHandle<ShaderTag> shader,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    auto* owner = RenderFacadeRegistry::Find(facade);
    return owner ? owner->PrepareSkinning(resources, shader, requests, matrices)
                 : PrepareExactNative(facade, resources, shader, requests, matrices);
}

bool prepared_skinning_detail::SupportsViaFacade(const IRenderer& facade) noexcept
{
    auto* owner = RenderFacadeRegistry::Find(facade);
    return owner ? owner->SupportsPreparedSkinning() : HasRegisteredBackend(facade);
}

CpuShadowTransferScope::CpuShadowTransferScope(IRenderer& renderer) noexcept
    : m_previous(std::exchange(s_cpuShadowTransfer, &renderer)) {}
CpuShadowTransferScope::~CpuShadowTransferScope()
{
    s_cpuShadowTransfer = m_previous;
}

bool TrySubmitPendingResourceUpdates(IRenderer& renderer)
{
    const cpu_trace::SourceScope traceAttempt(cpu_trace::Source::UNKNOWN, "AsyncResourceSubmit::Attempt");
    if (s_resourceSubmitActive) {
        const cpu_trace::SourceScope traceOutcome(cpu_trace::Source::UNKNOWN, "AsyncResourceSubmit::Reentry");
        return false;
    }
    const ResourceSubmitScope attemptScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    auto outcome = ResourceSubmitOutcome::UNKNOWN;
    if (!lookup.lock.owns_lock()) {
        outcome = ResourceSubmitOutcome::BUSY;
    }
    else if (lookup.owner) {
        outcome = lookup.owner->Transport().TrySubmitPendingCommands(EarlySubmitKind::CPU_SHADOW_TRANSFERS);
    }
    const cpu_trace::SourceScope traceOutcome(cpu_trace::Source::UNKNOWN,
        RESOURCE_SUBMIT_LABELS[static_cast<size_t>(outcome)]);
    return outcome == ResourceSubmitOutcome::SUCCESS;
}

bool TryStartOwnedSkinningReadAhead(IRenderer& renderer)
{
    if (s_resourceSubmitActive) {
        return false;
    }
    const ResourceSubmitScope attemptScope(s_resourceSubmitActive);
    const auto lookup = RenderFacadeRegistry::TryFind(renderer);
    if (!lookup.lock.owns_lock() || !lookup.owner) {
        return false;
    }
    const cpu_trace::SourceScope traceSource(cpu_trace::Source::UNKNOWN, "SkinningReadAhead::Submit");
    return lookup.owner->Transport().TrySubmitPendingCommands(EarlySubmitKind::SKINNING_READ_AHEAD) == ResourceSubmitOutcome::SUCCESS;
}

bool RecordFrameTailOperation(IRenderContext& renderer, std::function<void()> operation)
{
    auto* owner = RenderFacadeRegistry::Find(renderer);
    return owner && owner->Transport().RecordFrameTail(std::move(operation));
}

} // namespace fbzz::renderer
