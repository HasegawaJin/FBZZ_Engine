/// @file    WaterCausticsPass.hpp
/// @brief   水面のコースティクスを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/CausticsResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>

namespace fbzz::renderer {

/// @brief 水面を通る光が作る集光模様 (コースティクス) を、HDR へ加算して描くパス。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class WaterCausticsPass final : public RenderPassWith<WaterCausticsPass> {
public:
    /// @brief 計画 (Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const RenderWaterState& water; ///< 水の計画 (媒質と界面を使う見込みか)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の更新・申告した資源の取得。
        const RenderViewLayout& layout; ///< ビューの解像度。
        const RenderPassInputs& passInputs; ///< 描画入力 (環境のコースティクス設定)・フレーム時刻。
        const RenderWaterState& water; ///< 水の計画 (媒質と界面を使う見込みか)。
        const RenderPassResourceAccess& access; ///< 失敗の記録 (ブラックボード) を読むための申告済みアクセス。
        RenderViewResources& view; ///< ビュー専用の資源。水の媒質の表・アトラス・界面と、コースティクスの深度コピー先 (確保のため書き込める)。
        const CommonRenderResources& common; ///< フレーム・ライトの定数バッファと、描画に使う PSO。
        const ShadowResources& shadow; ///< 影の定数バッファ。
        const PostProcessResources& postProcessResources; ///< ポストプロセスの定数バッファ。
        const CausticsResources& caustics; ///< コースティクスのシェーダーと代わりの模様。
    };

    std::string_view Name() const override { return "WaterCaustics"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(WaterCausticsPass, FBZZ_GRAPHICS_TEMPLATE_API);

}
