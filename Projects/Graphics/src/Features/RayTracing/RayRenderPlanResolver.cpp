/// @file    RayRenderPlanResolver.cpp
/// @brief   HYBRID / PATH_TRACING の効果と Path の復帰を副作用なしで決定する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/RayTracing/RayRenderPlanResolver.hpp>

namespace fbzz::renderer {
namespace {

RenderPlanReason ResolveRayPrerequisite(
    const GraphicsCapabilities& capabilities, const RayTracingAvailability& availability)
{
    if (!capabilities.inlineRayQuery) {
        return RenderPlanReason::INLINE_RAY_QUERY_UNAVAILABLE;
    }
    if (!capabilities.bindless) {
        return RenderPlanReason::BINDLESS_UNAVAILABLE;
    }
    if (!availability.raySceneReady) {
        return RenderPlanReason::RAY_SCENE_UNAVAILABLE;
    }
    return RenderPlanReason::NONE;
}

RayEffectPlan ResolveRayEffect(bool requested, bool covered, bool pipelineReady,
                               RenderPlanReason prerequisite)
{
    if (!requested) {
        return {};
    }
    if (prerequisite != RenderPlanReason::NONE) {
        return { false, prerequisite };
    }
    if (!covered) {
        return { false, RenderPlanReason::RAY_COVERAGE_INCOMPLETE };
    }
    if (!pipelineReady) {
        return { false, RenderPlanReason::RAY_PIPELINE_UNAVAILABLE };
    }
    return { true, RenderPlanReason::NONE };
}

RenderPlanReason ResolveHybridEffects(ResolvedRenderPlan& plan, const RenderModeRequest& request,
    const SceneRayCoverage& coverage, const RayTracingAvailability& availability, RenderPlanReason prerequisite)
{
    if (!request.rayShadow && !request.rayReflection && !request.rayDiffuseGi) {
        return RenderPlanReason::NO_RAY_EFFECT_REQUESTED;
    }

    plan.shadow = ResolveRayEffect(request.rayShadow, coverage.shadow, availability.shadowPipelineReady, prerequisite);
    plan.reflection = ResolveRayEffect(request.rayReflection, coverage.reflection, availability.reflectionPipelineReady, prerequisite);
    plan.diffuseGi = ResolveRayEffect(request.rayDiffuseGi, coverage.diffuseGi, availability.diffuseGiPipelineReady, prerequisite);
    if (plan.shadow.enabled || plan.reflection.enabled || plan.diffuseGi.enabled) {
        return RenderPlanReason::NONE;
    }

    // ビュー全体の復帰理由は、要求した効果のうちシャドウ、反射、拡散 GI の順で選ぶ。
    if (request.rayShadow) {
        return plan.shadow.fallbackReason;
    }
    if (request.rayReflection) {
        return plan.reflection.fallbackReason;
    }
    return plan.diffuseGi.fallbackReason;
}

RenderPlanReason ResolvePathVisibility(ResolvedRenderPlan& plan, const SceneRayCoverage& coverage,
    const RayTracingAvailability& availability, RenderPlanReason prerequisite)
{
    const bool gamePath = plan.pathProfile == PathTracingProfile::GAME;
    if (!gamePath && plan.pathProfile != PathTracingProfile::REFERENCE) {
        return RenderPlanReason::INVALID_REQUEST;
    }

    const auto effect = ResolveRayEffect(true, coverage.path, availability.pathPipelineReady, prerequisite);
    if (!effect.enabled) {
        return effect.fallbackReason;
    }
    if (gamePath && !availability.rasterSurfaceReady) {
        return RenderPlanReason::RASTER_SURFACE_UNAVAILABLE;
    }

    if (gamePath) {
        plan.rasterPlan.path = OpaqueRenderPath::DEFERRED;
    }
    else {
        plan.primaryVisibility = PrimaryVisibility::CAMERA_RAY;
    }
    return RenderPlanReason::NONE;
}

} // namespace

void ResolveRayTracingRenderPlan(const RayTracingPlanInputs& inputs, ResolvedRenderPlan& plan)
{
    const auto& request = inputs.request;
    const bool hybrid = request.mode == RenderMode::HYBRID;

    // セッションが実験機能を許可していなければ、保存された要求は保ったまま RASTER へ戻す。
    if (!inputs.ray.experimentalFeaturesEnabled) {
        const RayEffectPlan disabled{ false, RenderPlanReason::DEVELOPER_MODE_REQUIRED };
        if (hybrid) {
            if (request.rayShadow) {
                plan.shadow = disabled;
            }
            if (request.rayReflection) {
                plan.reflection = disabled;
            }
            if (request.rayDiffuseGi) {
                plan.diffuseGi = disabled;
            }
        }
        ApplyRasterFallback(plan, inputs.base, RenderPlanReason::DEVELOPER_MODE_REQUIRED);
        return;
    }

    // HYBRID はラスタの上に効果を重ねるので、ラスタ経路が無ければ復帰先もなく失敗にする。
    if (hybrid && !inputs.base.rasterPipelineReady) {
        plan.failureReason = RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE;
        return;
    }

    const auto prerequisite = ResolveRayPrerequisite(inputs.capabilities, inputs.ray);
    const auto reason = hybrid ? ResolveHybridEffects(plan, request, inputs.coverage, inputs.ray, prerequisite)
        : ResolvePathVisibility(plan, inputs.coverage, inputs.ray, prerequisite);
    if (reason == RenderPlanReason::NONE) {
        plan.effectiveMode = request.mode;
        plan.rayExecution = RayExecution::INLINE_RAY_QUERY;
        plan.failureReason = RenderPlanReason::NONE;
    } else {
        ApplyRasterFallback(plan, inputs.base, reason);
    }
}

} // namespace fbzz::renderer
