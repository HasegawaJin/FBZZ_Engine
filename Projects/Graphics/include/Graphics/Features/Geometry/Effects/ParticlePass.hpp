/// @file    ParticlePass.hpp
/// @brief   パーティクルの描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleGpuSort.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/View/Settings/ParticleSettings.hpp>
namespace fbzz::renderer {
/// @note パーティクル最大描画数。RenderSystem の VB/IB 確保と ParticlePass で共有する。
constexpr int kMaxParticleDraw = 10000;

/// @brief 粒子を優先度と距離の順に HDR へ描くパス。描いた内容は、反応マスクと重なり表示が再生できるよう、ブラックボードへ記録する。
/// @note RenderPassWith で書いたパス。Setup は部品を読まないので Plan は無い。
class ParticlePass final : public RenderPassWith<ParticlePass> {
public:
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源・カメラ・描画を許すレイヤー・シーン入力。
        RenderViewResources& view; ///< このビューの資源。屈折元の HDR の退避先 (particleSceneColorRT) を書く。
        const RenderEnvironmentState& environment; ///< 空の光 (IBL)。
        const RenderPassResourceAccess& access; ///< パス資源への経路。
        const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
        const ParticleSettings& particles; ///< 粒子の設定 (重なり表示)。
    };

    std::string_view Name() const override { return "Particle"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ParticlePass, FBZZ_GRAPHICS_TEMPLATE_API);
}
