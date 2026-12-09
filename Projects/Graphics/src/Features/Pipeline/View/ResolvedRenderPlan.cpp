/// @file    ResolvedRenderPlan.cpp
/// @brief   描画方式の解決を副作用なしで決定する。RASTER 以外の方式は拡張へ任せ、拡張が無ければ RASTER へ戻す。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::renderer {

const char* DescribeRenderPlanReason(RenderPlanReason reason)
{
    // 描画構成の判定理由 (RenderPlanReason) を、画面やログに出せる説明文へ変換する。
    // 描画方式が希望どおりにならず Raster へ戻ったときや、描画を準備できなかったときに、利用者が原因を知るために使う。
    // 呼ばれる時期: エディタの設定画面の表示や、レンダラーの初期化に失敗したときのログ。
    switch (reason) {
    case RenderPlanReason::NONE:
        return "";
    case RenderPlanReason::INVALID_REQUEST:
        return "The render mode or the Path profile is invalid.";
    case RenderPlanReason::NO_RAY_EFFECT_REQUESTED:
        return "No RT effect is selected.";
    case RenderPlanReason::INLINE_RAY_QUERY_UNAVAILABLE:
        return "The GPU does not support Inline RayQuery.";
    case RenderPlanReason::BINDLESS_UNAVAILABLE:
        return "The GPU does not support the required Bindless features.";
    case RenderPlanReason::RAY_SCENE_UNAVAILABLE:
        return "The scene for ray tracing is not ready.";
    case RenderPlanReason::RAY_COVERAGE_INCOMPLETE:
        return "Some required geometry, materials, or lights use unsupported representations.";
    case RenderPlanReason::RAY_PIPELINE_UNAVAILABLE:
        return "The render passes for the requested RT / Path mode are not ready.";
    case RenderPlanReason::RASTER_SURFACE_UNAVAILABLE:
        return "The Deferred surface inputs required for Game Path are missing.";
    case RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE:
        return "The Raster render path is not ready.";
    case RenderPlanReason::REQUIRED_OUTPUT_UNAVAILABLE:
        return "The output target is not ready.";
    case RenderPlanReason::DEVELOPER_MODE_REQUIRED:
        return "DeveloperMode is required for the experimental RT / Path Tracing features.";
    case RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE:
        return "No extension that handles this render mode is registered.";
    }
    return "Unknown render plan diagnostic.";
}

ResolvedRenderPlan ResolveRenderPlan(
    const RenderSettings& settings, const RenderModeRequest& request,
    const RenderAvailability& availability, const IRenderModeResolver* resolver)
{
    // 利用者の描画方式の希望 (request) と、今の準備状況 (availability) から、実際に使う描画構成を決める。副作用は無く、同じ入力なら同じ結果になる。
    // 方針: Raster は通常の経路だけで決め、Hybrid (ラスタとレイトレーシングの併用) と Path Tracing は拡張 (resolver) に任せる。誰も引き受けなければ Raster へ戻す。
    // 呼ばれる時期: ビューの描画構成を準備するたび (PrepareViewRenderPlan から)。
    ResolvedRenderPlan plan;
    plan.requestedMode = request.mode;
    plan.pathProfile = request.pathProfile;
    // 不透明物の描画方式 (Forward か Deferred か、必要なシェーダーが揃っているか) を決めて計画へ入れる。
    plan.rasterPlan = ResolveOpaqueRenderPlan(settings, availability.opaque);
    plan.clusteredLighting = settings.UsesClusteredLighting() && availability.clusteredLightingReady;
    // 出力先が準備できていなければ、これ以上決められないので途中の計画のまま返す。
    if (!availability.outputsReady) {
        return plan;
    }

    // RASTER と不正な要求は通常経路だけで決める。
    // 拡張に任せる描画方式かどうか。Hybrid と Path Tracing だけが対象。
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
    // 計画を Raster へ戻し、戻した理由 (fallbackReason) と、Raster も準備できていない場合の失敗理由 (failureReason) を記録する。
    plan.fallbackReason = reason;
    plan.failureReason = availability.rasterPipelineReady
        ? RenderPlanReason::NONE : RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE;
}

} // namespace fbzz::renderer
