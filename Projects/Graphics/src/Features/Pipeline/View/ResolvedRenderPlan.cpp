/// @file    ResolvedRenderPlan.cpp
/// @brief   描画方式の解決を副作用なしで決定する。RASTER 以外の方式は拡張へ任せ、拡張が無ければ RASTER へ戻す。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

const char* DescribeRenderPlanReason(RenderPlanReason reason)
{
    switch (reason) {
    case RenderPlanReason::NONE:
        return "";
    case RenderPlanReason::INVALID_REQUEST:
        return "描画モードまたは Path のプロファイルが不正です";
    case RenderPlanReason::NO_RAY_EFFECT_REQUESTED:
        return "RT 効果が選択されていません";
    case RenderPlanReason::INLINE_RAY_QUERY_UNAVAILABLE:
        return "GPU が Inline RayQuery に対応していません";
    case RenderPlanReason::BINDLESS_UNAVAILABLE:
        return "GPU が必要な Bindless 機能に対応していません";
    case RenderPlanReason::RAY_SCENE_UNAVAILABLE:
        return "レイトレーシング用のシーンを準備できていません";
    case RenderPlanReason::RAY_COVERAGE_INCOMPLETE:
        return "必要な形状・材質・光源に未対応の表現があります";
    case RenderPlanReason::RAY_PIPELINE_UNAVAILABLE:
        return "要求された RT / Path の描画パスを準備できていません";
    case RenderPlanReason::RASTER_SURFACE_UNAVAILABLE:
        return "Game Path に必要な Deferred の表面入力がありません";
    case RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE:
        return "Raster の描画経路を準備できていません";
    case RenderPlanReason::REQUIRED_OUTPUT_UNAVAILABLE:
        return "出力先を準備できていません";
    case RenderPlanReason::DEVELOPER_MODE_REQUIRED:
        return "RT / Path Tracing の実験機能には DeveloperMode が必要です";
    case RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE:
        return "この描画方式を担う拡張が登録されていません";
    }
    return "不明な描画構成の診断です";
}

ResolvedRenderPlan ResolveRenderPlan(
    const RenderSettings& settings, const RenderModeRequest& request,
    const RenderAvailability& availability, const IRenderModeResolver* resolver)
{
    ResolvedRenderPlan plan;
    plan.requestedMode = request.mode;
    plan.pathProfile = request.pathProfile;
    plan.rasterPlan = ResolveOpaqueRenderPlan(settings, availability.opaque);
    plan.clusteredLighting = settings.UsesClusteredLighting() && availability.clusteredLightingReady;
    if (!availability.outputsReady) {
        return plan;
    }

    // RASTER と不正な要求は通常経路だけで決める。
    const bool extensionMode = request.mode == RenderMode::HYBRID || request.mode == RenderMode::PATH_TRACING;
    if (!extensionMode) {
        const auto reason = request.mode == RenderMode::RASTER ? RenderPlanReason::NONE : RenderPlanReason::INVALID_REQUEST;
        ApplyRasterFallback(plan, availability, reason);
        return plan;
    }

    // HYBRID / PATH_TRACING の効果・前提の解決は拡張が引き受ける。誰も引き受けなければ RASTER へ戻す。
    if (resolver && resolver->Resolve(request, plan)) {
        return plan;
    }
    ApplyRasterFallback(plan, availability, RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE);
    return plan;
}

void ApplyRasterFallback(ResolvedRenderPlan& plan, const RenderAvailability& availability, RenderPlanReason reason)
{
    plan.fallbackReason = reason;
    plan.failureReason = availability.rasterPipelineReady
        ? RenderPlanReason::NONE : RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE;
}

} // namespace fbzz::renderer
