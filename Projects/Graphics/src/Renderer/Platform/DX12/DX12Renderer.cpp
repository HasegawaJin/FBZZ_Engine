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
        m_context.GetFrameSync().Flush();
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
    const size_t totalUploadBytes = uploadSizing.bytesPerFrame * DX12FrameSync::FRAME_COUNT;
    FBZZ_LOG_INFO("DX12Renderer: UploadArena initialized (%zu bytes/frame, %u frames, %zu bytes total)",
        uploadSizing.bytesPerFrame, DX12FrameSync::FRAME_COUNT, totalUploadBytes);
    if (uploadSizing.specified) {
        std::fprintf(stderr, "UPLOAD_ARENA_CONFIG bytesPerFrame=%zu frameCount=%u totalBytes=%zu\n",
            uploadSizing.bytesPerFrame, DX12FrameSync::FRAME_COUNT, totalUploadBytes);
    }
    if (!m_pipelines.Initialize(m_context.GetDevice(), m_context.SupportsBindless())) {
        FBZZ_LOG_ERROR("DX12Renderer::Init: PsoCache/RootSignature 初期化失敗");
        m_uploadArena.Shutdown();
        m_context.Shutdown();
        return false;
    }
    // 計測を初期化できなくても描画は続ける (台帳は非対応として初期化される)。
    (void)m_gpuProfiler.Initialize(m_context.GetDevice(), m_context.GetFrameSync());
    prepared_skinning_detail::RegisterBackend(*this, PrepareCapturedNative);
    return true;
}

std::unique_ptr<prepared_skinning_detail::NativeWork> DX12Renderer::PrepareCapturedNative(
    IRenderer& native, ResourceManager& resources, ResourceHandle<ShaderTag> shader,
    std::span<const CapturedSkinningRequest> requests, std::span<const math::Matrix4> matrices)
{
    auto& renderer = static_cast<DX12Renderer&>(native);
    if (renderer.m_context.GetFrameSync().IsComputeListOpen()) {
        return {};
    }
    if (!renderer.m_preparedSkinningPool) {
        renderer.m_preparedSkinningPool = CreatePreparedSkinningPool(renderer.m_context);
    }
    return PrepareDX12Skinning(renderer.m_preparedSkinningPool, renderer.m_context, renderer.m_pipelines.GetCache(),
        renderer.m_stateTracker, resources, shader, requests, matrices);
}

void DX12Renderer::Shutdown()
{
    prepared_skinning_detail::UnregisterBackend(*this);
    StopPreparedSkinningPool(m_preparedSkinningPool);
    EndComputeBatch();
    m_context.GetFrameSync().Flush();
    m_preparedSkinningPool.reset();
    m_iblBaker.reset();
    m_gpuProfiler.Shutdown();
    m_pipelines.Shutdown();
    m_stateTracker.Clear();
    m_uploadArena.Shutdown();
    m_context.Shutdown();
}

} // namespace fbzz::renderer
