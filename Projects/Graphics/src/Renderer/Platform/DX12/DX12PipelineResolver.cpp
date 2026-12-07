/// @file    DX12PipelineResolver.cpp
/// @brief   描画の PSO の要求・解決。描画先の資源から PSO の鍵に要る値を読む。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12PipelineResolver.hpp"

#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12RenderTarget.hpp"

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

bool DX12PipelineResolver::Initialize(ID3D12Device* device, bool bindlessEnabled)
{
    return m_cache.Initialize(device, bindlessEnabled);
}

void DX12PipelineResolver::Shutdown()
{
    m_cache.Shutdown();
}

ID3D12PipelineState* DX12PipelineResolver::ResolveDraw(const DrawCall& call, const DX12Shader& shader,
    const DX12PipelineState& state, const DX12RenderTarget* target, uint32_t explicitColorCount)
{
    const auto observation = target ? std::optional<DX12TargetObservation>{ObserveTarget(*target)} : std::nullopt;
    const bool meshShader = call.meshGroupCountX > 0;
    const auto inputs = MakeDrawInputs(&shader, state.GetDesc(), call.topology, meshShader, explicitColorCount,
                                       observation ? &*observation : nullptr);
    if (!inputs) {
        return nullptr;
    }
    // 準備段階で作った PSO を探す。無いときだけ旧経路で作り、作ったパスは台帳が数える。
    if (auto* prepared = m_cache.Find(*inputs)) {
        return prepared;
    }
    if (meshShader) {
        return m_cache.GetOrCreateMesh(shader, state.GetDesc(), call.topology, inputs->renderTargetFormat,
                                       inputs->renderTargetCount, inputs->reversedZ, inputs->withStencil);
    }
    return m_cache.GetOrCreate(shader, state.GetDesc(), call.topology, inputs->renderTargetFormat,
                               inputs->renderTargetCount, inputs->reversedZ, inputs->withStencil);
}

void DX12PipelineResolver::Request(const PipelineRequest& request, ResourceManager& resources)
{
    auto* shader = static_cast<DX12Shader*>(resources.Get(request.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(request.pipelineState));
    if (!shader || !state) {
        return;
    }

    // layout があれば資源を引かない。無ければ target から決め、描画先が解決できない要求は捨てる。
    std::optional<DX12TargetObservation> observation;
    if (!request.layout && request.target.IsValid()) {
        const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(request.target));
        if (!target) {
            return;
        }
        observation = ObserveTarget(*target);
    }
    const auto inputs = MakeRequestInputs(shader, state->GetDesc(), request.topology, request.meshShader,
        request.layout ? &*request.layout : nullptr, observation ? &*observation : nullptr);
    if (!inputs) {
        return;
    }
    m_cache.Request(*inputs);
}

void DX12PipelineResolver::Flush()
{
    m_cache.Flush();
}

uint64_t DX12PipelineResolver::GetLateBuildCount() const
{
    return m_cache.GetLateBuildCount();
}

} // namespace fbzz::renderer
