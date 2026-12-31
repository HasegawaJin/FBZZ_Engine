/// @file    ParticleOverdrawPass.hpp
/// @brief   パーティクルの重なり枚数を診断表示するパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/View/Settings/ParticleSettings.hpp>
namespace fbzz::renderer {

/// @brief パーティクルの重なり枚数を計数し、ヒートマップとして HDR へ重ねる診断のパス。
/// @note RenderPassWith で書いたパス。読む部品は Plan (計画) と Inputs (記録) の宣言に並ぶものだけ。
class ParticleOverdrawPass final : public RenderPassWith<ParticleOverdrawPass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const ParticleSettings& particles; ///< 重なり表示を有効にするか (overdrawView)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源の管理器・申告した資源の取得。
        const RenderViewLayout& layout; ///< 計数先の大きさ (ビューの解像度)。
        const RenderPassInputs& passInputs; ///< 読み戻した統計に付けるフレーム番号。
        const ParticleSettings& particles; ///< 重なり表示の設定 (読み戻し・モデルを含めるか)。
        const CommonRenderResources& common; ///< ヒートマップを上書きで描く PSO。
        RenderViewResources& view; ///< 計数先の RT (ビューごとに持つので、確保のため書き込める)。
    };

    std::string_view Name() const override { return "ParticleOverdraw"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ParticleOverdrawPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
