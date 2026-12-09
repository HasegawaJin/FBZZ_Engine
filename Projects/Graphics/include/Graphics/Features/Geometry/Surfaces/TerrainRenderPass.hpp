/// @file    TerrainRenderPass.hpp
/// @brief   抽出済み地形の色・影・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <span>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void SubmitTerrainShadowCasters(
    RenderViewInputs&                            ctx, RenderPassOutputs& out,
    const math::Frustum&                          lightFrustum,
    renderer::ResourceHandle<renderer::ShaderTag> shadowShader,
    renderer::ResourceHandle<renderer::PipelineStateTag> pipelineState,
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB,
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB
);

FBZZ_GRAPHICS_API void TerrainSelectionMaskSystem(RenderViewInputs& ctx);

/// @brief SubmitTerrainShadowCasters が引く地形の影の PSO (GPU 駆動・メッシュシェーダー経路) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。地形が無ければ何もしない。
/// @param[in] pipelineState 影の描画が使う PSO 記述。
/// @param[in] targets 影の描画先。無効なハンドルは読み飛ばす。
/// @note 通常の索引描画の影シェーダーはメッシュの影と共通なので、呼び出し側が別に要求する。
FBZZ_GRAPHICS_API void RequestTerrainShadowPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<PipelineStateTag> pipelineState, std::span<const ResourceHandle<RenderTargetTag>> targets);

/// @brief 深度先行描画 (DrawTerrainOccluderDepth) が引く地形の PSO を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と設定。GPU 遮蔽の地形描画が無効なら何もしない。
/// @param[in] target 遮蔽用の深度の描画先。無効なら何もしない。
FBZZ_GRAPHICS_API void RequestTerrainOccluderPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<RenderTargetTag> target);
[[nodiscard]] bool DrawTerrainOccluderDepth(RenderViewInputs& ctx, RenderPassOutputs& out);

/// @note 地形を «どこへ» 描くか。描き先とシェーダーだけが違い、収集と描画の手順は同じ。
/// @note 描き先 (GBuffer / Forward) はパス自身の属性として登録時に決めて持たせ、ctx.isDeferred では分けない。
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
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const override;
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, RenderViewInputs& ctx, RenderPassOutputs&) override;

private:
    TerrainDrawMode m_mode;  ///< このパスが描く地形の描画モード。
};

}
