/// @file    ThreadedRenderer.cpp
/// @brief   IRenderer の各呼び出しを、呼び出し表の分類に従って RenderCommandTransport へ記録・同期し、描画スレッドで実デバイスを呼ぶ。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "ThreadedRenderer.hpp"
#include "NativeCommandExecution.hpp"
#include "RenderFacadeRegistry.hpp"
#include "ThreadedImGuiRenderer.hpp"
#include "ThreadedRendererHooks.hpp"
#include <Graphics/Renderer/RendererFactory.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace fbzz::renderer {
namespace {

/// @brief 遅延実行する描画。キューが引数を所有し、実行先と資源管理者はキューの消化まで借用する。
struct SubmitCommand {
    IRenderer& renderer; ///< このキューを消化するネイティブ描画先。
    ResourceManager& resources; ///< 描画ハンドルを解決する作成元。
    DrawCall call; ///< 記録時点の描画引数。

    void operator()() const { renderer.Submit(call, resources); }
};

/// @brief 遅延実行する計算。記録側が引数を書き換えても投入済みの内容を維持する。
struct DispatchCommand {
    IRenderer& renderer; ///< このキューを消化するネイティブ描画先。
    ResourceManager& resources; ///< 計算ハンドルを解決する作成元。
    ComputeCall call; ///< 記録時点のディスパッチ引数。

    void operator()() const { renderer.Dispatch(call, resources); }
};

} // namespace

ThreadedRenderer::ThreadedRenderer(std::unique_ptr<IRenderer> native)
    : ThreadedRendererResources(m_transport, std::move(native)), m_capabilities(m_native->GetCapabilities()),
      m_supportsIndirectDraw(m_native->SupportsIndirectDraw()),
      m_supportsMeshShaders(m_native->SupportsMeshShaders()),
      m_width(m_native->GetWidth()), m_height(m_native->GetHeight()), m_vsync(m_native->GetVSync())
{
    m_native->SetCpuExecutor(this);
    RenderFacadeRegistry::Register(*this, *this);
}

ThreadedRenderer::~ThreadedRenderer()
{
    RenderFacadeRegistry::Unregister(*this);
    Shutdown();
}

void ThreadedRenderer::BeginCpuFrame(uint64_t serial)
{
    m_transport.BeginCpuFrame(serial);
}

void ThreadedRenderer::WaitForCpuFrame()
{
    m_transport.WaitForCpuFrame();
}

void ThreadedRenderer::CancelCpuFrame()
{
    m_transport.CancelCpuFrame();
}

bool ThreadedRenderer::SupportsPreparedSkinning() const noexcept
{
    return prepared_skinning_detail::HasRegisteredBackend(*m_native);
}

void ThreadedRenderer::ExecuteResourceOperation(const std::function<void()>& operation)
{
    SyncCall<RendererCall::ExecuteResourceOperation>(operation);
}

std::unique_ptr<prepared_skinning_detail::NativeWork> ThreadedRenderer::PrepareSkinning(ResourceManager& resources,
    ResourceHandle<ShaderTag> shader, std::span<const CapturedSkinningRequest> requests,
    std::span<const math::Matrix4> matrices)
{
    return SyncCall<RendererCall::PrepareSkinning>([&] { return prepared_skinning_detail::PrepareExactNative(*m_native, resources, shader, requests, matrices); });
}

bool ThreadedRenderer::RecordResourceUpdate(std::function<void()> operation)
{
    const bool cpuShadowTransfer = threaded_renderer_hooks::ConsumeCpuShadowTransfer(*this);
    const bool preservesBuffers = threaded_renderer_hooks::ConsumeBufferStatePreservingTransfer(*this);
    if (IsRenderThread()) {
        return false;
    }
    RecordCall<RendererCall::RecordResourceUpdate>(std::move(operation), OpaqueQueueOrigin::RESOURCE_UPDATE,
        preservesBuffers ? VertexBufferAccess::PRESERVING : VertexBufferAccess::UNKNOWN, cpuShadowTransfer);
    return true;
}

void ThreadedRenderer::Shutdown()
{
    m_transport.Shutdown([this] {
        CloseRecordedGpuViews();
        m_native->SetCpuExecutor(nullptr);
        m_native->Shutdown();
    });
}

void ThreadedRenderer::BeginFrame()
{
    if (m_resizePending) {
        const auto width = m_width, height = m_height;
        m_transport.Record([this, width, height] { m_native->Resize(width, height); });
        m_resizePending = false;
    }
    const auto serial = m_transport.ApplicationSerial();
    const bool recording = profiler::Profiler::IsEnabled();
    m_transport.RecordBufferStatePreserving([this, serial, recording] {
        m_workerFrameTimeline = profiler::frame_timeline::Begin(profiler::frame_timeline::Event::WORKER_FRAME, {}, 0, true);
        profiler::Profiler::SetEnabled(recording);
        profiler::Profiler::BeginFrame(serial, profiler::ProfileRecorder::NowMs());
        CloseRecordedGpuViews();
        m_native->BeginFrame();
    }, OpaqueQueueOrigin::BEGIN_FRAME);
}

void ThreadedRenderer::EndFrame()
{
    m_transport.EndCpuFrame([this] {
        CloseRecordedGpuViews();
        m_native->EndFrame();
        profiler::frame_timeline::End(m_workerFrameTimeline);
        m_workerFrameTimeline = 0;
        profiler::Profiler::EndFrame();
        std::lock_guard lock(m_snapshotMutex);
        m_completedGpuSnapshot = m_native->GpuProfGetSnapshot();
        m_completedGpuResults = m_native->GpuProfGetResults();
    });
}

void ThreadedRenderer::Clear(const math::Vector4& color)
{
    RecordBufferPreservingCall<RendererCall::Clear>([this, color] { m_native->Clear(color); });
}

void ThreadedRenderer::Submit(const DrawCall& call, ResourceManager& resources)
{
    RecordCall<RendererCall::Submit>(SubmitCommand{*m_native, resources, call});
}

void ThreadedRenderer::CullDraw(const ComputeCall& compute, const DrawCall& indirect, const DrawCall& fallback,
    ResourceManager& resources, const ComputeCall* setup)
{
    RecordCall<RendererCall::CullDraw>([this, compute, indirect, fallback, &resources,
            setup = setup ? std::optional<ComputeCall>(*setup) : std::nullopt] {
        native_command_execution::CullDraw(*m_native, resources, compute, indirect, fallback, setup ? &*setup : nullptr);
    });
}

void ThreadedRenderer::Dispatch(const ComputeCall& call, ResourceManager& resources)
{
    RecordCall<RendererCall::Dispatch>(DispatchCommand{*m_native, resources, call});
}

void ThreadedRenderer::ComputeComposite(const ComputeCall& compute, ResourceHandle<RenderTargetTag> target,
    const DrawCall& composite, ResourceManager& resources)
{
    RecordCall<RendererCall::ComputeComposite>([this, compute, target, composite, &resources] {
        FBZZ_PROFILE_SCOPE("Render::ComputeComposite");
        if (!m_native->TryDispatch(compute, resources)) {
            return;
        }
        m_native->SetRenderTarget(target, resources);
        m_native->Submit(composite, resources);
    });
    // 積んだ直後に、その時点までのコマンド列を公開する。
    m_transport.PublishPendingCommands();
}

bool ThreadedRenderer::TryDispatch(const ComputeCall& call, ResourceManager& resources)
{
    return SyncCall<RendererCall::TryDispatch>([&] { return m_native->TryDispatch(call, resources); });
}

void ThreadedRenderer::TryDispatchSequence(std::span<const ComputeCall> calls, std::span<uint8_t> receipts,
    ResourceManager& resources, bool stopOnFailure)
{
    SyncCall<RendererCall::TryDispatchSequence>([&] { native_command_execution::DispatchSequence(*m_native, resources, calls, receipts, stopOnFailure); });
}

bool ThreadedRenderer::RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target, ResourceManager& resources)
{
    return SyncCall<RendererCall::RenderDebugPreview>([&] { return m_native->RenderDebugPreview(call, target, resources); });
}

void ThreadedRenderer::BeginComputeBatch()
{
    RecordCall<RendererCall::BeginComputeBatch>([this] { m_native->BeginComputeBatch(); });
}

void ThreadedRenderer::EndComputeBatch()
{
    RecordCall<RendererCall::EndComputeBatch>([this] { m_native->EndComputeBatch(); });
}

bool ThreadedRenderer::BeginAsyncCompute(ResourceManager& resources)
{
    return SyncCall<RendererCall::BeginAsyncCompute>([&] { return m_native->BeginAsyncCompute(resources); });
}

void ThreadedRenderer::EndAsyncCompute()
{
    RecordCall<RendererCall::EndAsyncCompute>([this] { m_native->EndAsyncCompute(); });
}

void ThreadedRenderer::SetRenderWhenOccluded(bool enabled)
{
    RecordCall<RendererCall::SetRenderWhenOccluded>([this, enabled] { m_native->SetRenderWhenOccluded(enabled); });
}

void ThreadedRenderer::Resize(uint32_t width, uint32_t height)
{
    // WM_SIZE から Present 待ちへ入らない。次の物理フレーム開始前に Render Thread で適用する。
    m_width = width;
    m_height = height;
    m_resizePending = true;
}

void ThreadedRenderer::SetVSync(bool enabled)
{
    m_vsync = enabled;
    RecordCall<RendererCall::SetVSync>([this, enabled] { m_native->SetVSync(enabled); });
}

void ThreadedRenderer::SetRenderTarget(ResourceHandle<RenderTargetTag> target, ResourceManager& resources)
{
    RecordBufferPreservingCall<RendererCall::SetRenderTarget>([this, target, &resources] { m_native->SetRenderTarget(target, resources); });
}

bool ThreadedRenderer::SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    if (colors.empty() || colors.size() > 8u) {
        return false;
    }
    std::array<RenderTargetColorAttachment, 8> owned{};
    std::copy(colors.begin(), colors.end(), owned.begin());
    return SyncCall<RendererCall::SetRenderTargetColors>([this, owned, count = colors.size(), &resources] {
        return m_native->SetRenderTargetColors(std::span{owned.data(), count}, resources);
    });
}

void ThreadedRenderer::RequestPipeline(const PipelineRequest& request, ResourceManager& resources)
{
    RecordCall<RendererCall::RequestPipeline>([this, request, &resources] { m_native->RequestPipeline(request, resources); });
}

void ThreadedRenderer::FlushPipelineRequests()
{
    RecordCall<RendererCall::FlushPipelineRequests>([this] { m_native->FlushPipelineRequests(); });
}

uint64_t ThreadedRenderer::GetLatePipelineBuildCount() const
{
    return const_cast<ThreadedRenderer*>(this)->SyncCall<RendererCall::GetLatePipelineBuildCount>([&] { return m_native->GetLatePipelineBuildCount(); });
}

void ThreadedRenderer::ClearDepth()
{
    RecordCall<RendererCall::ClearDepth>([this] { m_native->ClearDepth(); });
}

void ThreadedRenderer::ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    RecordCall<RendererCall::ClearDepthRegion>([=, this] { m_native->ClearDepthRegion(x, y, width, height); });
}

void ThreadedRenderer::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    RecordCall<RendererCall::SetViewport>([=, this] { m_native->SetViewport(x, y, width, height); });
}

void ThreadedRenderer::SetRenderTargetFace(ResourceHandle<RenderTargetTag> target, uint32_t face, uint32_t mip, ResourceManager& resources)
{
    RecordCall<RendererCall::SetRenderTargetFace>([this, target, face, mip, &resources] { m_native->SetRenderTargetFace(target, face, mip, resources); });
}

bool ThreadedRenderer::BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources)
{
    return SyncCall<RendererCall::BuildAccelerationStructure>([&] { return m_native->BuildAccelerationStructure(handle, resources); });
}

void ThreadedRenderer::GpuProfBeginFrame()
{
    RecordCall<RendererCall::GpuProfBeginFrame>([this] { m_native->GpuProfBeginFrame(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

void ThreadedRenderer::GpuProfEndFrame()
{
    RecordCall<RendererCall::GpuProfEndFrame>([this] { m_native->GpuProfEndFrame(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

void ThreadedRenderer::GpuProfBeginPass(const char* name)
{
    RecordCall<RendererCall::GpuProfBeginPass>([this, name = std::string(name ? name : "Unnamed")] {
        if (m_recordedGpuViews.empty() || m_recordedGpuViews.back()) {
            m_native->GpuProfBeginPass(name.c_str());
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

void ThreadedRenderer::GpuProfEndPass(const char* name)
{
    RecordCall<RendererCall::GpuProfEndPass>([this, name = std::string(name ? name : "Unnamed")] {
        if (m_recordedGpuViews.empty() || m_recordedGpuViews.back()) {
            m_native->GpuProfEndPass(name.c_str());
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

bool ThreadedRenderer::GpuProfBeginView(const GpuProfilerViewMetadata& metadata)
{
    return SyncCall<RendererCall::GpuProfBeginView>([&] { return m_native->GpuProfBeginView(metadata); });
}

void ThreadedRenderer::GpuProfEndView()
{
    RecordCall<RendererCall::GpuProfEndView>([this] { m_native->GpuProfEndView(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

bool ThreadedRenderer::GpuProfRecordView(const GpuProfilerViewMetadata& metadata)
{
    // Only the worker owns recording success; metadata is copied before producer inputs can change.
    /// @see https://docs.godotengine.org/en/stable/classes/class_renderingserver.html#class-renderingserver-method-call-on-render-thread Queued render-thread calls.
    RecordCall<RendererCall::GpuProfRecordView>([this, metadata] {
        const bool parentEnabled = m_recordedGpuViews.empty() || m_recordedGpuViews.back();
        const bool opened = parentEnabled && m_native->GpuProfBeginView(metadata);
        m_recordedGpuViews.push_back(opened);
    }, OpaqueQueueOrigin::GPU_PROFILER);
    return true;
}

void ThreadedRenderer::GpuProfEndRecordedView()
{
    RecordCall<RendererCall::GpuProfEndRecordedView>([this] {
        assert(!m_recordedGpuViews.empty());
        if (m_recordedGpuViews.empty()) {
            return;
        }
        const bool opened = m_recordedGpuViews.back();
        m_recordedGpuViews.pop_back();
        if (opened) {
            m_native->GpuProfEndView();
        }
    }, OpaqueQueueOrigin::GPU_PROFILER);
}

void ThreadedRenderer::GpuProfCollect()
{
    RecordCall<RendererCall::GpuProfCollect>([this] { m_native->GpuProfCollect(); }, OpaqueQueueOrigin::GPU_PROFILER);
}

const std::vector<GpuPassProfile>& ThreadedRenderer::GpuProfGetResults() const
{
    std::lock_guard lock(m_snapshotMutex);
    m_gpuResults = m_completedGpuResults;
    return m_gpuResults;
}

const GpuProfilerSnapshot& ThreadedRenderer::GpuProfGetSnapshot() const
{
    std::lock_guard lock(m_snapshotMutex);
    m_gpuSnapshot = m_completedGpuSnapshot;
    return m_gpuSnapshot;
}

void ThreadedRenderer::CloseRecordedGpuViews()
{
    // A synchronous operation may have executed a begin before CancelCpuFrame discarded its pending end.
    while (!m_recordedGpuViews.empty()) {
        const bool opened = m_recordedGpuViews.back();
        m_recordedGpuViews.pop_back();
        if (opened) {
            m_native->GpuProfEndView();
        }
    }
}

RendererBundle EnableRenderThread(RendererBundle native)
{
    if (!native.renderer || !native.imguiRenderer) {
        return {};
    }
    auto renderer = std::make_unique<ThreadedRenderer>(std::move(native.renderer));
    auto imgui = std::make_unique<ThreadedImGuiRenderer>(renderer->Transport(), std::move(native.imguiRenderer));
    return {std::move(renderer), std::move(imgui)};
}

} // namespace fbzz::renderer
