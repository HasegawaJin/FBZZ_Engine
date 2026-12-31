/// @file    DeferredLightingPass.hpp
/// @brief   Deferred のライティングパス (最終の照明と、SSR に渡す反射ソースの照明)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Frame/Constants/ClusterLightConstantsCB.hpp>
#include <Graphics/Frame/Passes/Context/RenderEnvironmentState.hpp>
#include <Graphics/Frame/Passes/Context/RenderFeatureState.hpp>
#include <Graphics/Frame/Passes/Context/RenderPassResourceAccess.hpp>
#include <Graphics/Frame/Passes/Context/RenderViewState.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/Settings/AdvancedGraphicsSettings.hpp>
#include <Graphics/Frame/View/Settings/PostProcessSettings.hpp>
namespace fbzz::renderer {

struct DeferredResources;
struct DrawCall;
struct RenderViewResources;

/// @brief ライティングのパス 2 種が計画 (Setup) で読む部品。
struct DeferredLightingPlan {
    const RenderWaterState& water; ///< 水の媒質アトラスを読む見込みか (waterMediumPlanned)。
    const RenderScreenSpaceState& screenSpace; ///< AO と反射 (外部・画面空間) を読む見込みか。
    const ContactShadowSettings& contactShadow; ///< 接触影の結果を読む見込みか (enabled)。
};

/// @brief ライティングのパス 2 種が記録 (Run) で読む部品。
struct DeferredLightingInputs {
    const ViewCore& core; ///< 描画の記録・資源・カメラ・照明・シーン入力。
    const RenderViewResources& view; ///< このビューの資源 (定数バッファ・水の媒質・反射の結果)。
    const RenderEnvironmentState& environment; ///< IBL とライトプローブ。
    const RenderScreenSpaceState& screenSpace; ///< AO と反射の計画。
    const RenderWaterState& water; ///< 水の媒質を使うか。
    const RenderPassResourceAccess& access; ///< パス資源への経路。
    const ContactShadowSettings& contactShadow; ///< 接触影を束縛するか。
    const PostProcessSettings& postProcess; ///< SSAO の強さ (ambientOcclusion.intensity)。
};

/// @brief 描画コールへ結び付けた資源と光源の渡し方に合う、ライティングのシェーダーを選ぶ。
/// @param[in] deferred シェーダーのハンドルの持ち主。
/// @param[in] dc 資源を結び付け終えた描画コール。
/// @param[in] mode ビューの光源の渡し方。
/// @return 水域の表かライトプローブが結び付いているか、光源を標本で間引いていれば、その計算を持つシェーダー。どれも無ければ省いた版 (色は同じ)。
[[nodiscard]] FBZZ_GRAPHICS_API ResourceHandle<ShaderTag> SelectLightingShader(const DeferredResources& deferred, const DrawCall& dc,
    ClusterLightMode mode);

/// @brief ライティングを記録する (2 種のパスの共通の本体)。
/// @param[in] in 記録で読む部品。
/// @param[in,out] out 統計と提出数の書き込み先。
/// @param[in] reflectionSource true のとき、SSR に渡す反射合成前の照明入力 (反射ソース) として描く。
void RecordDeferredLighting(const DeferredLightingInputs& in, RenderPassOutputs& out, bool reflectionSource);

/// @brief Deferred の最終ライティング。GBuffer から照明・AO・反射を合成して HDR へ書く。
/// @note RenderPassWith で書いたパス。反射ソースのパスとは Setup の申告 (反射の読み取りの有無) が違うので別のクラスにしてある。
class DeferredLightingPass final : public RenderPassWith<DeferredLightingPass> {
public:
    using Plan = DeferredLightingPlan;
    using Inputs = DeferredLightingInputs;

    std::string_view Name() const override { return "DeferredLighting"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};

/// @brief SSR に渡す反射合成前の照明 (反射ソース) を描くパス。外部反射・SSR の結果は読まない。
class ReflectionSourceLightingPass final : public RenderPassWith<ReflectionSourceLightingPass> {
public:
    using Plan = DeferredLightingPlan;
    using Inputs = DeferredLightingInputs;

    std::string_view Name() const override { return "ReflectionSourceLighting"; }
    FBZZ_GRAPHICS_API void Setup(PassBuilder& builder, const Plan& plan) const;
    FBZZ_GRAPHICS_API void Run(PassResources& resources, const Inputs& in, RenderPassOutputs& out);
};
FBZZ_DECLARE_PASS_WITH(DeferredLightingPass, FBZZ_GRAPHICS_TEMPLATE_API);
FBZZ_DECLARE_PASS_WITH(ReflectionSourceLightingPass, FBZZ_GRAPHICS_TEMPLATE_API);
}
