/// @file    MeshTrailRenderPass.hpp
/// @brief   MeshTrailComponent のサンプル更新と Mesh / SkinnedMesh 残像 DrawCall 発行。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

/// @brief 抽出済みメッシュ残像 (動く物体の軌跡のコピー) を HDR へ重ねて描くパス。
/// @note RenderPassWith で書いたパス。読む部品は Inputs の宣言に並ぶものだけ。Setup は部品を読まないので Plan は無い。
/// @note RenderPipeline::`AddPass<MeshTrailRenderPass>()` で登録する。
class MeshTrailRenderPass final : public RenderPassWith<MeshTrailRenderPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・遮蔽判定・描画を許すレイヤー・シーン入力。
        const RenderCullingState& culling; ///< 境界球に足すカリング余白。
        const CommonRenderResources& common; ///< フレーム・オブジェクトの定数バッファ。
        const TrailResources& trail; ///< 残像のシェーダーと PSO。
    };

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(MeshTrailRenderPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
