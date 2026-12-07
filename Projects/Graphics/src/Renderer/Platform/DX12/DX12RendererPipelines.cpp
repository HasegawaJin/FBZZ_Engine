/// @file    DX12RendererPipelines.cpp
/// @brief   DirectX 12 の描画器の PSO の要求・解決と、シェーダー再読み込み前の PSO の解放 (IRenderContext の PSO 要求)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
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
/// @brief 描画先の資源から、PSO の鍵に要る値を読み取る。
/// @param[in] target 束縛中または要求された描画先。
DX12TargetObservation ObserveTarget(const DX12RenderTarget& target)
{
    DX12TargetObservation observation;
    observation.colorFormat = target.GetColorFormat();
    observation.colorCount = target.GetColorCount();
    observation.reversedZ = target.IsReversedZ();
    observation.withStencil = target.HasStencil();
    return observation;
}

} // namespace

bool DX12Renderer::PrepareShaderReload()
{
    // Flush は提出済みのコマンドだけを待つ。記録中の PSO を解放してはならない。
    if (m_context.IsFrameOpen()) {
        FBZZ_LOG_WARN("DX12Renderer: shader reload rejected while a frame is recording");
        return false;
    }
    m_context.Flush();
    m_psoCache.ClearPipelines();
    InvalidateRootCbvCache();
    return true;
}

ID3D12PipelineState* DX12Renderer::ResolveDrawPipeline(const DrawCall& call, const DX12Shader& shader,
                                                      const DX12PipelineState& state, const DX12RenderTarget* target)
{
    // 鍵の描画先の部分は MakeTargetKey が決める (RequestPipeline と同じ規則)。MRT では明示した色の枚数を優先する。
    const auto observation = target ? std::optional<DX12TargetObservation>{ObserveTarget(*target)} : std::nullopt;
    const DX12PipelineTargetKey targetKey = MakeTargetKey(
        m_currentColorAttachmentCount, observation ? &*observation : nullptr, DX12Context::BACK_BUFFER_FORMAT);
    const DXGI_FORMAT colorFormat = targetKey.colorFormat;
    const uint32_t colorCount = targetKey.colorCount;
    const bool reversedZ = targetKey.reversedZ;
    const bool withStencil = targetKey.withStencil;
    if (state.GetDesc().stencil != StencilMode::OFF && !withStencil) {
        return nullptr;
    }
    // 準備段階で作った PSO を探す。無いときだけ旧経路で作り、作ったパスは台帳が数える。
    const bool meshShader = call.meshGroupCountX > 0;
    const DX12PsoCache::GraphicsPipelineInputs inputs{
        &shader, state.GetDesc(), call.topology, colorFormat, colorCount, reversedZ, withStencil, meshShader};
    if (auto* prepared = m_psoCache.Find(inputs)) {
        return prepared;
    }
    if (meshShader) {
        return m_psoCache.GetOrCreateMesh(shader, state.GetDesc(), call.topology, colorFormat, colorCount, reversedZ, withStencil);
    }
    return m_psoCache.GetOrCreate(shader, state.GetDesc(), call.topology, colorFormat, colorCount, reversedZ, withStencil);
}

void DX12Renderer::RequestPipeline(const PipelineRequest& request, ResourceManager& resources)
{
    auto* shader = static_cast<DX12Shader*>(resources.Get(request.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(request.pipelineState));
    if (!shader || !state) {
        return;
    }

    // 描画先の部分の鍵は ResolveDrawPipeline と同じ MakeTargetKey で決める。
    // layout があれば資源を引かない (描画先が未作成の初回フレームや、枚数が資源と違う MRT)。無ければ target から決める。
    DX12PipelineTargetKey targetKey;
    if (request.layout) {
        targetKey = MakeTargetKey(*request.layout);
    } else if (request.target.IsValid()) {
        const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(request.target));
        if (!target) {
            return;
        }
        const DX12TargetObservation observation = ObserveTarget(*target);
        targetKey = MakeTargetKey(0, &observation, DX12Context::BACK_BUFFER_FORMAT);
    } else {
        targetKey = MakeTargetKey(0, nullptr, DX12Context::BACK_BUFFER_FORMAT);
    }
    if (state->GetDesc().stencil != StencilMode::OFF && !targetKey.withStencil) {
        return;
    }
    m_psoCache.Request({shader, state->GetDesc(), request.topology, targetKey.colorFormat, targetKey.colorCount,
                        targetKey.reversedZ, targetKey.withStencil, request.meshShader});
}

void DX12Renderer::FlushPipelineRequests()
{
    m_psoCache.Flush();
}

uint64_t DX12Renderer::GetLatePipelineBuildCount() const
{
    return m_psoCache.GetLateBuildCount();
}

} // namespace fbzz::renderer
