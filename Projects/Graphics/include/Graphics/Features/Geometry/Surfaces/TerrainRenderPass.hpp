/// @file    TerrainRenderPass.hpp
/// @brief   抽出済み地形の色・影・選択描画。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Features/Geometry/GeometryDrawParts.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/ViewVisibility.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <span>
namespace fbzz::renderer {
/// @brief 選択中の地形を選択マスクへ描く。
/// @param[in] core 描画の記録・資源・描画を許すレイヤー・シーン入力。
/// @param[in] selection 選択の輪郭を描くビューか (selectionOutlineEnabled)。
FBZZ_GRAPHICS_API void TerrainSelectionMaskSystem(const ViewCore& core, const RenderSelectionState& selection);

/// @brief 地形の遮蔽用の深度だけを描く。
/// @param[in] visibility 描画先・設定・遮蔽の状態を読む部品の束。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @return 1 つでも提出したら true。
[[nodiscard]] bool DrawTerrainOccluderDepth(const ViewVisibility& visibility, RenderPassOutputs& out);

/// @note 地形を «どこへ» 描くか。描き先とシェーダーだけが違い、収集と描画の手順は同じ。
/// @note 描き先 (GBuffer / Forward) はパスの種類 (TerrainGBufferPass / TerrainForwardPass) で決め、isDeferred では分けない。
enum class TerrainDrawMode {
    GBuffer,  ///< GBuffer へ書く (Deferred 本体 / Forward のプリパス)
    Forward,  ///< HDR へ直接ライティング結果を描く
};

/// @brief 地形を GBuffer へ描くパス (Deferred 本体、または Forward のプリパス)。
/// @note RenderPassWith で書いたパス。Setup は部品を読まないので Plan は無い。
class TerrainGBufferPass final : public RenderPassWith<TerrainGBufferPass> {
public:
    using Inputs = GeometryPassInputs;

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::TERRAIN_GBUFFER; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};

/// @brief 地形を HDR へ直接ライティングして描くパス (Forward)。
/// @note RenderPassWith で書いたパス。水の媒質を使う見込みだけ Plan で読む。
class TerrainForwardPass final : public RenderPassWith<TerrainForwardPass> {
public:
    /// @brief 計画 (Setup) が読む部品。
    struct Plan {
        const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    };
    using Inputs = GeometryPassInputs;

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::TERRAIN_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(TerrainGBufferPass, FBZZ_GRAPHICS_TEMPLATE_API);
FBZZ_DECLARE_PASS_WITH(TerrainForwardPass, FBZZ_GRAPHICS_TEMPLATE_API);

}
