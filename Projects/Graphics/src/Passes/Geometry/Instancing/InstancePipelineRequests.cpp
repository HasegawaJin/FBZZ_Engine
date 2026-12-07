/// @file    InstancePipelineRequests.cpp
/// @brief   配置物の描画が引く PSO を、描画の準備段階で要求する。部品ごとの分岐は InstanceSetSubmitter と同じ条件で拾う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstancePassPlan.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceResidentSet.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Passes/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Passes/Geometry/MaterialPipelines.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include "../RenderScenePassHelpers.hpp"
#include <array>
#include <span>

namespace fbzz::renderer::instancing {
/// @brief 配置物の 1 パスぶんの PSO 要求を、InstanceSetSubmitter の部品ごとの分岐と同じ条件で集める。
class InstancePipelineRequester {
public:
    /// @param[in,out] sink 要求の受け取り口。
    /// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿。
    /// @param[in] pass 要求するパスの種類。
    /// @param[in] targets 描画先。無効なハンドルは読み飛ばす。
    InstancePipelineRequester(PipelineRequestSink& sink, const RenderPassContext& ctx, InstancePass pass,
        std::span<const ResourceHandle<RenderTargetTag>> targets)
        : m_sink(sink), m_ctx(ctx), m_pass(pass), m_targets(targets)
    {
    }

    /// @brief 配置物が無ければ何もせず、あれば全入力の全部品の要求を集める。
    void Collect() const;

private:
    /// @brief 部品 1 つぶんの要求 (常駐・個別描画のシェーダーとクラスターのメッシュシェーダー) を集める。
    /// @param[in,out] cache シェーダーの引き先。
    /// @param[in] part 要求を集める描画部品。
    void CollectPart(InstanceResources& cache, const RenderInstancePart& part) const;

    /// @brief 全描画先へ (シェーダー, PSO 記述) の要求を足す。無効な描画先は読み飛ばす。
    void RequestShaderPipeline(ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) const;

    PipelineRequestSink& m_sink; ///< 要求の受け取り口。
    const RenderPassContext& m_ctx; ///< 描画対象の RenderInputs と描画先の登録簿。
    InstancePass m_pass; ///< 要求するパスの種類。
    std::span<const ResourceHandle<RenderTargetTag>> m_targets; ///< 描画先。
};

void InstancePipelineRequester::RequestShaderPipeline(ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) const
{
    for (const auto target : m_targets) {
        if (target.IsValid()) {
            RequestDrawPipeline(m_sink, shader, state, target);
        }
    }
}

void InstancePipelineRequester::Collect() const
{
    const RenderPassContext& ctx = m_ctx;
    const InstancePass pass = m_pass;
    if (!ctx.renderInputs || ctx.renderInputs->View().instances.empty()) {
        return;
    }
    auto& cache = ctx.resources.Lifetime().AcquireOwnedSystem<InstanceResources>();
    const bool forwardPass = pass == InstancePass::FORWARD;
    const bool shadowPass = pass == InstancePass::SHADOW;
    for (const auto& input : ctx.renderInputs->View().instances) {
        if (!HasValidInput(ctx, input)) {
            continue;
        }
        if (shadowPass ? !InstancePassPlan::ShadowCaster(input, ctx.isDeferred, 0)
                       : forwardPass && !InstancePassPlan::Forward(input, ctx.isDeferred, 0)) {
            continue;
        }
        for (const auto& part : input.parts) {
            CollectPart(cache, part);
        }
    }
}

void InstancePipelineRequester::CollectPart(InstanceResources& cache, const RenderInstancePart& part) const
{
    const RenderPassContext& ctx = m_ctx;
    PipelineRequestSink& sink = m_sink;
    const auto targets = m_targets;
    const InstancePass pass = m_pass;
    const bool forwardPass = pass == InstancePass::FORWARD;
    const bool shadowPass = pass == InstancePass::SHADOW;
    const bool capturePass = pass == InstancePass::CAPTURE;
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && !ctx.settings.IsWireframe()
        && ctx.renderer.SupportsMeshShaders();
    const auto& material = part.mesh.material;
    if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
        && material.capabilities.blend != BlendMode::OPAQUE_BLEND) {
        return;
    }
    const bool standard = material.shaderCapabilities.SupportsGBuffer();
    if ((pass == InstancePass::GBUFFER && !standard) || (forwardPass && ctx.isDeferred && standard)) {
        return;
    }
    // 撮影は専用の文脈 (Forward 経路) で描くので、要求側の経路には依らず全部品を上位集合として要求する。
    const auto state = shadowPass || capturePass
        ? GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND, material.doubleSided, material.depthBias,
                                 material.depthBiasSlope, false)
        : MaterialPipeline(ctx, material);
    // 常駐データで描くシェーダーと、インスタンシングが使えないときの個別描画のシェーダー。
    ResourceHandle<ShaderTag> resident = cache.shaders[ResidentShaderSlot(pass, material)];
    ResourceHandle<ShaderTag> individual;
    switch (pass) {
    case InstancePass::GBUFFER:
        individual = ctx.handles.gbufferShader;
        break;
    case InstancePass::FORWARD:
    case InstancePass::CAPTURE:
        resident = cache.ForwardShader(ctx.resources, material);
        individual = material.shader;
        break;
    case InstancePass::VELOCITY:
        individual = cache.shaders[DRAW_VELOCITY_SHADER];
        break;
    default:
        individual = UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
        break;
    }
    RequestShaderPipeline(resident, state);
    RequestShaderPipeline(individual, state);
    // 葉の揺れを持つクラスター LOD は、メッシュシェーダー経路で描く (SubmitSet の clustered と同じ条件)。
    const bool clustered = meshlets && LeafAnimated(material) && part.mesh.Geometry().clusterLod
        && (pass == InstancePass::GBUFFER || shadowPass);
    if (!clustered) {
        return;
    }
    const auto meshPass = pass == InstancePass::GBUFFER ? MeshletDrawPass::GBUFFER
        : UsesAlphaShadow(material) ? MeshletDrawPass::SHADOW_MASKED : MeshletDrawPass::SHADOW;
    for (const auto target : targets) {
        RequestMeshletPipeline(sink, ctx.resources, meshPass, state, target);
    }
}
} // namespace fbzz::renderer::instancing

namespace fbzz::renderer {
void RequestInstanceGBufferPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::GBUFFER)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::GBUFFER, targets).Collect();
}
void RequestInstanceForwardPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::HDR)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::FORWARD, targets).Collect();
}
void RequestInstanceVelocityPipelines(PipelineRequestSink& sink, const RenderPassContext& context)
{
    const std::array targets{context.resourceRegistry.Target(resname::VELOCITY)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::VELOCITY, targets).Collect();
}
void RequestInstanceShadowPipelines(PipelineRequestSink& sink, const RenderPassContext& context,
    std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::SHADOW, targets).Collect();
}
void RequestInstanceCapturePipelines(PipelineRequestSink& sink, const RenderPassContext& context,
    ResourceHandle<RenderTargetTag> target)
{
    const std::array targets{target};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::CAPTURE, targets).Collect();
}
} // namespace fbzz::renderer
