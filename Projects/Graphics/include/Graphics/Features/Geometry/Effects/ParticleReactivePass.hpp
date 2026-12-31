/// @file    ParticleReactivePass.hpp
/// @brief   パーティクルが TAA へ与える影響のマスクを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
namespace fbzz::renderer {
/// @brief 粒子の描画記録を反応マスクへ描き直し、TAA が粒子の履歴を信用しすぎないようにするパス。
/// @note RenderPassWith で書いたパス。TAA を使うかは、ビューを組む側が RenderScreenSpaceState::taaActive へ載せている。
class ParticleReactivePass final : public RenderPassWith<ParticleReactivePass> {
public:
    /// @brief 計画 (IsEnabled・Setup) が読む部品。中身が前回と同じなら計画を省ける。
    struct Plan {
        const RenderScreenSpaceState& screenSpace; ///< ビューを組む側が決めた画面空間の計画 (taaActive)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源・描画先の解像度。
        RenderViewResources& view; ///< このビューの資源。反応マスクの描画先 (particleReactiveRT) を書く。
    };

    std::string_view Name() const override { return "ParticleReactive"; }
    FBZZ_GRAPHICS_API bool IsEnabled(const Plan& plan) const;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ParticleReactivePass, FBZZ_GRAPHICS_TEMPLATE_API);
}
