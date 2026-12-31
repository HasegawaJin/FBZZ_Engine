/// @file    WaterInterfacePass.hpp
/// @brief   画素ごとに手前の可視水面を記録する水面境界パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {
/// @brief 水面を下から見たときの境界を、画素ごとに手前の可視水面として記録するパス。
/// @note WaterForward と同じメッシュとビュー定数を使い、画素ごとに手前の可視水面を記録する。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class WaterInterfacePass final : public RenderPassWith<WaterInterfacePass> {
public:
    /// @brief 計画 (Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const RenderWaterState& water; ///< 水の計画 (媒質と界面を使う見込みか)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・カメラ・申告した資源の取得。
        const RenderWaterState& water; ///< 水の計画 (媒質と界面を使う見込みか)。
        const RenderPassResourceAccess& access; ///< 失敗の記録 (ブラックボード) を読むための申告済みアクセス。
        const RenderViewResources& view; ///< ビュー専用の資源。水の媒質の表と界面の描画先。
        const SSRSettings& ssr; ///< SSR の設定 (水面のカメラ定数へ渡す有効フラグ)。
    };

    std::string_view Name() const override { return "WaterInterface"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(WaterInterfacePass, FBZZ_GRAPHICS_TEMPLATE_API);

} // namespace fbzz::renderer
