/// @file    ForwardTransparentPass.hpp
/// @brief   透明・水面の Forward 描画パス。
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
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

struct RenderViewResources;

/// @brief 透明パス 3 種 (ForwardTransparentPass・DeferredForwardTransparentPass・WaterfallSurfacesPass) が計画 (Setup) で読む部品。
struct ForwardTransparentPlan {
    const RenderScreenSpaceState& screenSpace; ///< GBuffer の深度が書き終わっているか (gbufferDepthReady。屈折・画面空間の読み取りの申告に要る) と、画面空間の AO を読む見込みか (aoProvider)。
    const ContactShadowSettings& contactShadow; ///< 接触影の結果を読む見込みか (enabled)。
    const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
};

/// @brief 透明パス 3 種が記録 (Run) で読む部品。
struct ForwardTransparentInputs {
    const ViewCore& core; ///< 描画の記録・資源・カメラ・照明・シーン入力。
    RenderViewResources& view; ///< このビューの資源。屈折の元になる HDR の退避先 (particleSceneColorRT) を確保して書く。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
    const RenderPassResourceAccess& access; ///< パス資源への経路。
    const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
    const ShadowSettings& shadow; ///< 影の定数を GPU へ書くときの設定。
};

/// @brief Forward 経路の透明な物を HDR へ描くパス (滝以外)。
/// @note RenderPassWith で書いたパス。Deferred 経路の透明パスと滝のパスは、読む部品は同じで名前だけが違う別のクラス。
class ForwardTransparentPass final : public RenderPassWith<ForwardTransparentPass> {
public:
    using Plan = ForwardTransparentPlan;
    using Inputs = ForwardTransparentInputs;

    std::string_view Name() const override { return "ForwardTransparent"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};

/// @brief Deferred 経路の透明な物を HDR へ描くパス (滝以外)。
/// @note パス名の "DeferredForwardTransparent" は、保存済みの passOverrides との互換性のために維持する。
class DeferredForwardTransparentPass final : public RenderPassWith<DeferredForwardTransparentPass> {
public:
    using Plan = ForwardTransparentPlan;
    using Inputs = ForwardTransparentInputs;

    std::string_view Name() const override { return "DeferredForwardTransparent"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};

/// @brief 滝の面だけを HDR へ描くパス。滝が 1 つも無いビューでは何も描かない。
/// @note GBuffer を読まない (滝は屈折しない) ので、Setup は GBuffer の読み取りを申告しない。
class WaterfallSurfacesPass final : public RenderPassWith<WaterfallSurfacesPass> {
public:
    using Plan = ForwardTransparentPlan;
    using Inputs = ForwardTransparentInputs;

    std::string_view Name() const override { return "WaterfallSurfaces"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(ForwardTransparentPass, FBZZ_GRAPHICS_TEMPLATE_API);
FBZZ_DECLARE_PASS_WITH(DeferredForwardTransparentPass, FBZZ_GRAPHICS_TEMPLATE_API);
FBZZ_DECLARE_PASS_WITH(WaterfallSurfacesPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
