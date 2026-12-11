/// @file    ForwardOpaquePass.hpp
/// @brief   Forward ビューの不透明メッシュ描画パス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderPassNames.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

struct RenderViewResources;

/// @brief Forward ビューの不透明メッシュを HDR へ直接描くパス。
/// @note RenderPassWith で書いたパス。計画 (Setup) は、GPU 遮蔽・画面空間の遮蔽・水の媒質を読む見込みだけを読む。
class ForwardOpaquePass final : public RenderPassWith<ForwardOpaquePass> {
public:
    /// @brief 計画 (Setup) が読む部品。
    struct Plan {
        const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか (Hi-Z・間接引数を読む申告に要る)。
        const RenderScreenSpaceState& screenSpace; ///< GBuffer の深度が書き終わっているか (gbufferDepthReady) と、画面空間の AO を読む見込みか (ssaoEnabled・gtaoActive)。
        const ContactShadowSettings& contactShadow; ///< 接触影の結果を読む見込みか (enabled)。
        const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    };
    /// @brief 記録 (Run) が読む部品。
    struct Inputs {
        const ViewCore& core; ///< 描画の記録・資源・カメラ・照明・シーン入力。
        const RenderViewResources& view; ///< このビューの資源 (拡張グラフィックスの定数バッファなど)。
        const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
        const RenderPassResourceAccess& access; ///< パス資源への経路。
        const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
        const ShadowSettings& shadow; ///< 影の定数を GPU へ書くときの設定。
    };

    std::string_view Name() const override { return passname::FORWARD_OPAQUE; }
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_FORWARD; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ForwardOpaquePass, FBZZ_GRAPHICS_API);
}
