/// @file    InstancePipelineRequests.cpp
/// @brief   配置物の描画が引く PSO を、描画の準備段階で要求する。部品ごとの分岐は InstanceSetSubmitter と同じ条件で拾う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstancePassPlan.hpp"
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceResidentSet.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Instancing/InstanceRenderPasses.hpp>
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/MaterialPipelines.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IStructuredBuffer.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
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
    InstancePipelineRequester(PipelineRequestSink& sink, const RenderViewInputs& ctx, InstancePass pass,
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
    const RenderViewInputs& m_ctx; ///< 描画対象の RenderInputs と描画先の登録簿。
    InstancePass m_pass; ///< 要求するパスの種類。
    std::span<const ResourceHandle<RenderTargetTag>> m_targets; ///< 描画先。
};

void InstancePipelineRequester::RequestShaderPipeline(ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) const
{
    // 指定の (シェーダー, PSO) の組を、有効な描画先すべてに対して依頼する。
    for (const auto target : m_targets) {
        if (target.IsValid()) {
            RequestDrawPipeline(m_sink, shader, state, target);
        }
    }
}

void InstancePipelineRequester::Collect() const
{
    // 配置物の全入力・全部品について、必要な PSO の依頼を集める。配置物が無ければ何もしない。入力が不正なもの、このパスで描かないものは飛ばす。
    const RenderViewInputs& ctx = m_ctx;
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

namespace {

/// @brief 部品がこのパスで描かれるか。Forward や G-buffer は不透明のみ、G-buffer と Forward は標準材質かで担当が分かれる。
bool PassDrawsPart(const RenderViewInputs& ctx, InstancePass pass, const RenderMaterial& material)
{
    if ((pass == InstancePass::FORWARD || pass == InstancePass::GBUFFER)
        && !IsOpaqueBlend(material.capabilities.blend)) {
        return false;
    }
    // 標準の (G-buffer に描ける) 材質かで、G-buffer と Forward のどちらで描くかが分かれる。このパスで描かない部品は依頼しない。
    const bool standard = material.shaderCapabilities.SupportsGBuffer();
    return !((pass == InstancePass::GBUFFER && !standard)
        || (pass == InstancePass::FORWARD && ctx.isDeferred && standard));
}

/// @brief インスタンシングが使えないときの個別描画のシェーダーを、パスごとに選ぶ。
ResourceHandle<ShaderTag> IndividualShader(const RenderViewInputs& ctx, InstanceResources& cache, InstancePass pass,
                                           const RenderMaterial& material)
{
    switch (pass) {
    case InstancePass::GBUFFER:
        return ctx.handles.gbufferShader;
    case InstancePass::FORWARD:
    case InstancePass::CAPTURE:
        return material.shader;
    case InstancePass::VELOCITY:
        return cache.shaders[DRAW_VELOCITY_SHADER];
    default:
        return UsesAlphaShadow(material) ? cache.shaders[DRAW_ALPHA_SHADOW_SHADER] : ctx.handles.shadowShader;
    }
}

} // namespace

void InstancePipelineRequester::CollectPart(InstanceResources& cache, const RenderInstancePart& part) const
{
    // 部品 1 つぶんの PSO の依頼を集める。描画側 (InstanceSetSubmitter) が部品ごとに選ぶシェーダーと PSO と同じ条件で選ぶ。違うと、描画のときに PSO が無く、実行時に作られて処理が止まる。
    const RenderViewInputs& ctx = m_ctx;
    PipelineRequestSink& sink = m_sink;
    const auto targets = m_targets;
    const InstancePass pass = m_pass;
    const bool shadowPass = pass == InstancePass::SHADOW;
    const bool capturePass = pass == InstancePass::CAPTURE;
    // メッシュシェーダー (メッシュを小さな塊に分けて GPU で処理する方式) で描くか。
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && !ctx.settings.IsWireframe()
        && ctx.info.SupportsMeshShaders();
    const auto& material = part.mesh.material;
    // このパスで描かない部品は依頼しない。
    if (!PassDrawsPart(ctx, pass, material)) {
        return;
    }
    // 撮影は専用の文脈 (Forward 経路) で描くので、要求側の経路には依らず全部品を上位集合として要求する。
    // PSO の記述。影と撮影は不透明で固定、その他は材質から決める。
    const auto state = shadowPass || capturePass
        ? GetOrCreateMaterialPSO(ctx.resources, BlendMode::OPAQUE_BLEND, material.doubleSided, material.depthBias,
                                 material.depthBiasSlope, renderer::MaterialFillMode::SOLID)
        : MaterialPipeline(ctx, material);
    // 常駐データで描くシェーダーと、インスタンシングが使えないときの個別描画のシェーダー。
    // パスごとに、常駐データで描くシェーダー (resident) と、個別に描くシェーダー (individual) を選ぶ。
    ResourceHandle<ShaderTag> resident = cache.shaders[ResidentShaderSlot(pass, material)];
    if (pass == InstancePass::FORWARD || pass == InstancePass::CAPTURE) {
        resident = cache.ForwardShader(ctx.resources, material);
    }
    const ResourceHandle<ShaderTag> individual = IndividualShader(ctx, cache, pass, material);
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
void RequestInstanceGBufferPipelines(PipelineRequestSink& sink, const RenderViewInputs& context)
{
    // G-buffer パスで使う配置物の PSO を依頼する。描画先は G-buffer。
    const std::array targets{context.resourceRegistry.Target(resname::GBUFFER)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::GBUFFER, targets).Collect();
}
void RequestInstanceForwardPipelines(PipelineRequestSink& sink, const RenderViewInputs& context)
{
    // Forward パスで使う配置物の PSO を依頼する。描画先は HDR バッファー。
    const std::array targets{context.resourceRegistry.Target(resname::HDR)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::FORWARD, targets).Collect();
}
void RequestInstanceVelocityPipelines(PipelineRequestSink& sink, const RenderViewInputs& context)
{
    // 速度 (モーションベクター) のパスで使う配置物の PSO を依頼する。
    const std::array targets{context.resourceRegistry.Target(resname::VELOCITY)};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::VELOCITY, targets).Collect();
}
void RequestInstanceShadowPipelines(PipelineRequestSink& sink, const RenderViewInputs& context,
    std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    // 影のパスで使う配置物の PSO を依頼する。描画先は、呼び出し側が渡す影のテクスチャ。
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::SHADOW, targets).Collect();
}
void RequestInstanceCapturePipelines(PipelineRequestSink& sink, const RenderViewInputs& context,
    ResourceHandle<RenderTargetTag> target)
{
    // キューブマップなどの撮影で使う配置物の PSO を依頼する。
    const std::array targets{target};
    instancing::InstancePipelineRequester(sink, context, instancing::InstancePass::CAPTURE, targets).Collect();
}
} // namespace fbzz::renderer
