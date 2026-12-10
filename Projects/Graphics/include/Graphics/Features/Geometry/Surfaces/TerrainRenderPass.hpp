/// @file    TerrainRenderPass.hpp
/// @brief   抽出済み地形の色・影・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/IRenderPass.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <span>
namespace fbzz::renderer {
FBZZ_GRAPHICS_API void TerrainSelectionMaskSystem(const RenderViewInputs& ctx);

[[nodiscard]] bool DrawTerrainOccluderDepth(const RenderViewInputs& ctx, RenderPassOutputs& out);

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
    FBZZ_GRAPHICS_API void Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&) override;

private:
    TerrainDrawMode m_mode;  ///< このパスが描く地形の描画モード。
};

}
