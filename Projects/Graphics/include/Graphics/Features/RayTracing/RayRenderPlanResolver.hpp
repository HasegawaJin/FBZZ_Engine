/// @file    RayRenderPlanResolver.hpp
/// @brief   HYBRID / PATH_TRACING の描画方式を、能力・被覆・準備結果から実行可能な構成へ解決する (RayTracing 拡張側)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 通常経路の ResolveRenderPlan は RASTER だけを解決し、これらの方式は IRenderModeResolver 越しにここへ任せる。
/// @note RenderMode::HYBRID / PATH_TRACING と設定項目は、保存される設定データとして通常経路に残る。
/// @see Docs/design/RayTracing.md
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/RHI/Platform/GraphicsCapabilities.hpp>
#include <Graphics/Frame/View/RenderMode.hpp>

namespace fbzz::renderer {

/// @note 効果に届く形状・opacity・必要な BSDF / 光源の対応を呼び出し側で証明する。
/// @note path は profile の対応範囲と、GAME で許可した近似を解決した結果。
struct SceneRayCoverage {
    bool shadow = false; ///< 影を落とすシーン要素をレイ追跡で扱えるか。
    bool reflection = false; ///< 反射に必要な形状とマテリアルをレイ追跡で扱えるか。
    bool diffuseGi = false; ///< 間接拡散光に必要な形状とマテリアルをレイ追跡で扱えるか。
    bool path = false; ///< 要求したプロファイルでシーンをパストレースできるか。
};

/// @note 当該ビュー・Scene / device 世代・寸法の、レイ追跡側の準備結果。ハンドルの存在だけで true にしない。
/// @note パスの実装・シェーダー・必須資源が揃った場合だけ pipelineReady を true にする。
struct RayTracingAvailability {
    /// @note ホストのセッション方針。false なら保存された RT 要求を保持したまま Raster へ戻す。
    bool experimentalFeaturesEnabled = false;
    bool raySceneReady = false; ///< 現在のシーンに対応するレイ追跡資源を使えるか。
    bool shadowPipelineReady = false; ///< レイ追跡による影を記録できるか。
    bool reflectionPipelineReady = false; ///< レイ追跡による反射を記録できるか。
    bool diffuseGiPipelineReady = false; ///< レイ追跡による間接拡散光を記録できるか。
    bool pathPipelineReady = false; ///< パストレーシングのパスを記録できるか。
    bool rasterSurfaceReady = false; ///< レイ描画の入力になるラスタ描画面が揃っているか。
};

/// @brief ResolveRayTracingRenderPlan の入力。借用は呼び出しの間だけ有効。
struct RayTracingPlanInputs {
    const RenderModeRequest& request; ///< 保存された描画方式の要求。mode は HYBRID または PATH_TRACING。
    const GraphicsCapabilities& capabilities; ///< GPU の能力 (Inline RayQuery・bindless)。
    const SceneRayCoverage& coverage; ///< シーンの被覆。
    const RayTracingAvailability& ray; ///< レイ追跡側の準備結果。
    const RenderAvailability& base; ///< 通常経路の準備結果。ラスタ経路が使えるかを読む。
};

/// @brief HYBRID / PATH_TRACING の効果・前提・復帰を解決し、計画へ書く。
/// @note GPU 資源の生成・Scene 走査・設定変更を行わない。初期 RT は Inline と bindless を要求する。
/// @note GAME は専用 GBuffer の準備を要求する。通常の Forward プリパスでは代用しない。
/// @pre plan は通常経路が requestedMode・pathProfile・rasterPlan・clusteredLighting まで埋めた計画。出力面は準備済み。
/// @param[in] inputs 要求・能力・被覆・準備結果。
/// @param[in,out] plan 方式 (effectiveMode)・効果・レイの実行方式・復帰の理由を書く計画。
FBZZ_GRAPHICS_API void ResolveRayTracingRenderPlan(const RayTracingPlanInputs& inputs, ResolvedRenderPlan& plan);

/// @brief ResolveRenderPlan へ渡す、RT の解決の入口。テストや拡張が借用した値で組む。
class RayTracingModeResolver final : public IRenderModeResolver {
public:
    /// @param[in] capabilities GPU の能力。呼び出しの間だけ有効であること。
    /// @param[in] coverage シーンの被覆。呼び出しの間だけ有効であること。
    /// @param[in] ray レイ追跡側の準備結果。呼び出しの間だけ有効であること。
    /// @param[in] base 通常経路の準備結果。呼び出しの間だけ有効であること。
    RayTracingModeResolver(const GraphicsCapabilities& capabilities, const SceneRayCoverage& coverage,
        const RayTracingAvailability& ray, const RenderAvailability& base)
        : m_capabilities(capabilities), m_coverage(coverage), m_ray(ray), m_base(base)
    {
    }

    /// @return 常に true (HYBRID / PATH_TRACING は RT が引き受ける)。
    [[nodiscard]] bool Resolve(const RenderModeRequest& request, ResolvedRenderPlan& plan) const override
    {
        ResolveRayTracingRenderPlan({request, m_capabilities, m_coverage, m_ray, m_base}, plan);
        return true;
    }

private:
    const GraphicsCapabilities& m_capabilities; ///< GPU の能力への借用。
    const SceneRayCoverage& m_coverage; ///< シーンの被覆への借用。
    const RayTracingAvailability& m_ray; ///< レイ追跡側の準備結果への借用。
    const RenderAvailability& m_base; ///< 通常経路の準備結果への借用。
};

} // namespace fbzz::renderer
