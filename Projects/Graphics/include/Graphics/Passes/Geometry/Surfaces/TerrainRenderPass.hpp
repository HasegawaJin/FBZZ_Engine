/// @file    TerrainRenderPass.hpp
/// @brief   抽出済み地形の色・影・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <span>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void SubmitTerrainShadowCasters(
    RenderPassContext&                            ctx,
    const math::Frustum&                          lightFrustum,
    renderer::ResourceHandle<renderer::ShaderTag> shadowShader,
    renderer::ResourceHandle<renderer::PipelineStateTag> pipelineState,
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB,
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB
);

FBZZ_GRAPHICS_API void TerrainSelectionMaskSystem(RenderPassContext& ctx);

/// @brief SubmitTerrainShadowCasters が引く地形の影の PSO (GPU 駆動・メッシュシェーダー経路) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。地形が無ければ何もしない。
/// @param[in] pipelineState 影の描画が使う PSO 記述。
/// @param[in] targets 影の描画先。無効なハンドルは読み飛ばす。
/// @note 通常の索引描画の影シェーダーはメッシュの影と共通なので、呼び出し側が別に要求する。
FBZZ_GRAPHICS_API void RequestTerrainShadowPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<PipelineStateTag> pipelineState, std::span<const ResourceHandle<RenderTargetTag>> targets);

/// @brief 深度先行描画 (DrawTerrainOccluderDepth) が引く地形の PSO を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。GPU 遮蔽の地形描画が無効なら何もしない。
/// @param[in] target 遮蔽用の深度の描画先。無効なら何もしない。
FBZZ_GRAPHICS_API void RequestTerrainOccluderPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<RenderTargetTag> target);
[[nodiscard]] bool DrawTerrainOccluderDepth(RenderPassContext& ctx);

/// @note 地形を «どこへ» 描くか。描き先とシェーダーだけが違い、収集と描画の手順は同じ。
/// @note ctx.isDeferred で分けないのは、以前は Forward の GBuffer プリパスの間だけ
/// @note isDeferred を立てて地形を «入れ子で» Execute しており、その経路では Setup が
/// @note 呼ばれず申告をホスト側のラムダが代理していたため。描き先はパス自身の属性として
/// @note 登録時に決めて持たせる。
enum class TerrainDrawMode {
    GBuffer,  ///< GBuffer へ書く (Deferred 本体 / Forward のプリパス)
    Forward,  ///< HDR へ直接ライティング結果を描く
};

/// @note IRenderPass 実装 — RenderPipeline::`AddPass<TerrainRenderPass>(mode)` で登録する。
class TerrainRenderPass final : public IRenderPass {
public:
    explicit TerrainRenderPass(TerrainDrawMode mode) : m_mode(mode) {}

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override
    {
        return m_mode == TerrainDrawMode::GBuffer ? OcclusionDepthRole::TERRAIN_GBUFFER
                                                  : OcclusionDepthRole::TERRAIN_FORWARD;
    }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderPassContext& ctx) override;

private:
    TerrainDrawMode m_mode;
};

}
