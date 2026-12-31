/// @file    GBufferPass.hpp
/// @brief   Deferred の GBuffer と Forward の深度・法線プリパスを描くパス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/ShadowSettings.hpp>
namespace fbzz::renderer {

struct RenderViewResources;

/// @brief GBuffer 系の 2 つのパス (GBufferPass・DepthNormalPrepassPass) が記録 (Run) で読む部品。
/// @note 描画の束 (GeometryDrawParts) の 4 つの部品に、影の設定と、書き込む作業用の定数バッファを足した形。
struct GBufferPassInputs {
    const ViewCore& core; ///< 描画の記録・資源・カメラ・描画を許すレイヤー・シーン入力・照明。
    RenderViewResources& view; ///< このビューの資源。材質定数の共有バッファ (gbufferMaterialCB) を作って書く。
    const RenderEnvironmentState& environment; ///< IBL・ライトプローブ・面撮影の b8。
    const RenderPassResourceAccess& access; ///< パス資源への経路。
    const RenderScreenSpaceState& screenSpace; ///< 画面空間 AO・接触影の出力と、GBuffer の深度が書き終わっているか (前方描画の束縛が読む)。
    const ShadowSettings& shadow; ///< 影の定数を GPU へ書くときの設定。
};

/// @brief 計画 (IsEnabled・Setup) が読む部品。GBuffer 系の 2 つのパスで同じ。
struct GBufferPassPlan {
    const RenderGpuOcclusionPlan& gpuOcclusion; ///< GPU 遮蔽を使う見込みか (Hi-Z・間接引数を読む申告に要る)。
};

/// @brief Deferred 本経路の GBuffer パス。不透明メッシュの材質・法線・深度を GBuffer へ書く。
/// @note RenderPassWith で書いたパス。Forward のプリパスは別のクラス (DepthNormalPrepassPass)。
class GBufferPass final : public RenderPassWith<GBufferPass> {
public:
    using Plan = GBufferPassPlan;
    using Inputs = GBufferPassInputs;

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    OcclusionDepthRole GetOcclusionDepthRole() const override { return OcclusionDepthRole::MESH_GBUFFER; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};

/// @brief Forward 経路の «深度と法線のプリパス»。画面空間効果への入力だけを作る。
/// @note Forward に GBuffer は無い。DeferredLighting は動かず、ここで書いた値を読むのは
/// @note SSAO / GTAO / SSR / 接触影だけ。同じ RT を使うだけで役割が違う。
/// @see Docs/design/pipeline-boundary.md §4
class DepthNormalPrepassPass final : public RenderPassWith<DepthNormalPrepassPass> {
public:
    using Plan = GBufferPassPlan;
    using Inputs = GBufferPassInputs;

    FBZZ_GRAPHICS_API std::string_view Name() const override;
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(GBufferPass, FBZZ_GRAPHICS_TEMPLATE_API);
FBZZ_DECLARE_PASS_WITH(DepthNormalPrepassPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
