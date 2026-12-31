/// @file    TrailRenderPass.hpp
/// @brief   TrailComponent を更新し、マイタージョイント付きリボンとして透明描画するシステム。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

/// @brief 軌跡 (トレイル) を HDR へ、遠い順に重ねて描くパス。
/// @note RenderPassWith で書いたパス。読む部品は Inputs の宣言に並ぶものだけ。Setup は部品を読まないので Plan は無い。
/// @note RenderPipeline::`AddPass<TrailRenderPass>()` で登録する。
class TrailRenderPass final : public RenderPassWith<TrailRenderPass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・遮蔽判定・カメラ・描画を許すレイヤー・シーン入力。
        const RenderPassInputs& passInputs; ///< フレーム時刻 (軌跡の模様のアニメーション)。
        const CommonRenderResources& common; ///< フレームの定数バッファ。
        const TrailResources& trail; ///< 軌跡のシェーダーと PSO。
    };

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(TrailRenderPass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
