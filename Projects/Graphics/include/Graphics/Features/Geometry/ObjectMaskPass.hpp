/// @file    ObjectMaskPass.hpp
/// @brief   選択物のマスクを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
namespace fbzz::renderer {

/// @brief 申告された GameObject のシルエットを、値つきでオブジェクトマスクへ描くパス。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class ObjectMaskPass final : public RenderPassWith<ObjectMaskPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const RenderSelectionState& selection; ///< アクティブなオブジェクト輪郭要求があるか (objectMaskEnabled)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・可視判定・描画を許すレイヤー・シーン入力。
        const RenderSelectionState& selection; ///< オブジェクトマスクを描くビューか (objectMaskEnabled)。
        const CommonRenderResources& common; ///< フレームの定数バッファ。
        const OutlineMaskResources& outline; ///< マスクのシェーダー・PSO・定数バッファ。
    };

    std::string_view Name() const override { return "ObjectMask"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
private:
    int m_loggedLive = -1; ///< 最後にログへ出した live マスク申告数。内訳が変わったときだけ 1 行出すための記録。
    int m_loggedResolved = -1; ///< 最後にログへ出した解決済みグループ数。
    int m_loggedDraws = -1; ///< 最後にログへ出した描画メッシュ数。
};
FBZZ_DECLARE_PASS_WITH(ObjectMaskPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
