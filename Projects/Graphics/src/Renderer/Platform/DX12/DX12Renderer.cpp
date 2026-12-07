/// @file    DX12Renderer.cpp
/// @brief   DirectX 12 の描画器の生成・初期化・終了と、スキニング入口。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include "DX12Renderer.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include "Resources/DX12AccelerationStructure.hpp"
#include "Resources/DX12Buffer.hpp"
#include "Resources/DX12ConstantBuffer.hpp"
#include "Commands/DX12UploadArenaSizing.hpp"
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12PipelineTargetKey.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12Texture.hpp"
#include "Baking/DX12IblBaker.hpp"
#include "Baking/DX12HdriBaker.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12StructuredBuffer.hpp"
#include <Graphics/Renderer/Resources/BindlessIndices.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

namespace fbzz::renderer {

namespace {
std::atomic<uint64_t> gpuProfilerDeviceEpoch{1}; ///< 初期化ごとに割り当てる GPU 計測デバイスの世代。
auto ReadUploadArenaSizing()
{
    char* configuredMiB = nullptr;
    size_t configuredLength = 0;
    const auto configReadResult = _dupenv_s(&configuredMiB, &configuredLength, "FBZZ_DX12_UPLOAD_ARENA_MIB");
    const auto uploadSizing = upload_arena_detail::ParseUploadArenaMiB(
        configuredMiB ? std::string_view{configuredMiB} : std::string_view{},
        configuredMiB != nullptr || configReadResult != 0);
    std::free(configuredMiB);
    if (!uploadSizing.valid) {
        FBZZ_LOG_WARN("DX12Renderer: invalid FBZZ_DX12_UPLOAD_ARENA_MIB; expected 16/32/64/128; using 16 MiB");
    }
    return uploadSizing;
}

} // namespace

/// @note out-of-line 定義。ここは DX12IblBaker.hpp を include 済みなので、m_iblBaker
/// @note (unique_ptr<DX12IblBaker>) のデリーターを完全型として実体化できる。
DX12Renderer::DX12Renderer() = default;

DX12Renderer::~DX12Renderer()
{
    prepared_skinning_detail::UnregisterBackend(*this);
    StopPreparedSkinningPool(m_preparedSkinningPool);
    if (m_preparedSkinningPool) {
        m_context.Flush();
    }
}

bool DX12Renderer::Init(HWND hwnd, uint32_t width, uint32_t height)
{
    ConfigureBindingDiagnostics();
    const auto uploadSizing = ReadUploadArenaSizing();

    if (!m_context.Initialize(hwnd, width, height)) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: DX12Context 初期化失敗");
        return false;
    }
    if (!m_uploadArena.Initialize(m_context.GetDevice(), uploadSizing.bytesPerFrame)) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: UploadArena 初期化失敗");
        m_context.Shutdown();
        return false;
    }
    // 確保した Upload Heap の容量を記録する。明示設定時は INFO ログ無効でも確認できるようにする。
    const size_t totalUploadBytes = uploadSizing.bytesPerFrame * DX12Context::FRAME_COUNT;
    FBZZ_LOG_INFO("DX12Renderer: UploadArena initialized (%zu bytes/frame, %u frames, %zu bytes total)",
        uploadSizing.bytesPerFrame, DX12Context::FRAME_COUNT, totalUploadBytes);
    if (uploadSizing.specified) {
        std::fprintf(stderr, "UPLOAD_ARENA_CONFIG bytesPerFrame=%zu frameCount=%u totalBytes=%zu\n",
            uploadSizing.bytesPerFrame, DX12Context::FRAME_COUNT, totalUploadBytes);
    }
    if (!m_psoCache.Initialize(m_context.GetDevice(), m_context.SupportsBindless())) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: PsoCache/RootSignature 初期化失敗");
        m_uploadArena.Shutdown();
        m_context.Shutdown();
        return false;
    }
    m_gpuDeviceEpoch = gpuProfilerDeviceEpoch.fetch_add(1, std::memory_order_relaxed);
    m_gpuPhysicalFrameSerial = 0;
    m_gpuProfilerRecording = false;
    const bool profilerReady = InitializeGpuProfiler();
    m_gpuProfilerLedger.Reset(m_gpuDeviceEpoch, profilerReady);
    if (!profilerReady) {
        FBZZ_LOG_WARN("DX12Renderer: GPUプロファイラーを初期化できませんでした");
    }
    prepared_skinning_detail::RegisterBackend(*this, PrepareCapturedNative);
    return true;
}

std::unique_ptr<prepared_skinning_detail::NativeWork> DX12Renderer::PrepareCapturedNative(
    IRenderer& native, ResourceManager& resources, ResourceHandle<ShaderTag> shader,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    auto& renderer = static_cast<DX12Renderer&>(native);
    if (renderer.m_context.IsComputeListOpen()) {
        return {};
    }
    if (!renderer.m_preparedSkinningPool) {
        renderer.m_preparedSkinningPool = CreatePreparedSkinningPool(renderer.m_context);
    }
    return PrepareDX12Skinning(renderer.m_preparedSkinningPool, renderer.m_context, renderer.m_psoCache,
        renderer.m_stateTracker, resources, shader, requests, matrices);
}

void DX12Renderer::Shutdown()
{
    prepared_skinning_detail::UnregisterBackend(*this);
    StopPreparedSkinningPool(m_preparedSkinningPool);
    EndComputeBatch();
    m_context.Flush();
    m_preparedSkinningPool.reset();
    m_iblBaker.reset();
    if (m_gpuReadback && m_gpuMappedTimestamps) {
        m_gpuReadback->Unmap(0, nullptr);
    }
    m_gpuMappedTimestamps = nullptr;
    m_gpuReadback.Reset();
    m_gpuQueryHeap.Reset();
    m_gpuTimestampFrequency = 0;
    m_gpuProfilerRecording = false;
    m_gpuProfilerLedger.Reset(m_gpuDeviceEpoch, false);
    m_psoCache.Shutdown();
    m_stateTracker.Clear();
    m_uploadArena.Shutdown();
    m_context.Shutdown();
}

void DX12Renderer::InvalidateRootCbvCache()
{
    m_lastRootCbv.fill(0);
    m_rootCbvCacheValid = false;
    m_lastGraphicsRootSignature = nullptr;
    m_lastPipelineState = nullptr;
    m_lastDescriptorHeap = nullptr;
}

} // namespace fbzz::renderer
