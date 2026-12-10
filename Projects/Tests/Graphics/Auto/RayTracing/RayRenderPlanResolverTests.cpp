/// @file    RayRenderPlanResolverTests.cpp
/// @brief   RT / Path の描画方式の解決 (GPU 能力・表現被覆・資源失敗によるモードと効果の復帰) を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Features/RayTracing/RayRenderPlanResolver.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::tests {
namespace {

class RayRenderPlanResolverTest : public testkit::Fixture {};

/// @brief 通常経路とレイ追跡側の準備結果を、1 つの値で組むためのテスト用の束。
struct PreparedAvailability : renderer::RenderAvailability, renderer::RayTracingAvailability {};

/// @brief 通常経路の ResolveRenderPlan に、レイ追跡の解決 (RayTracingModeResolver) を差し込んで計画を作る。
renderer::ResolvedRenderPlan ResolvePlan(const renderer::RenderSettings& settings,
    const renderer::RenderModeRequest& request, const renderer::GraphicsCapabilities& capabilities,
    const renderer::SceneRayCoverage& coverage, const PreparedAvailability& availability)
{
    const renderer::RayTracingModeResolver resolver(capabilities, coverage, availability, availability);
    return renderer::ResolveRenderPlan(settings, request, availability, &resolver);
}

renderer::GraphicsCapabilities RayCapabilities()
{
    return { true, true, true };
}

renderer::SceneRayCoverage CoveredScene()
{
    return { true, true, true, true };
}

PreparedAvailability PreparedResources()
{
    PreparedAvailability availability;
    availability.outputsReady = true;
    availability.rasterPipelineReady = true;
    availability.opaque = { true, true, true };
    availability.clusteredLightingReady = true;
    availability.raySceneReady = true;
    availability.shadowPipelineReady = true;
    availability.reflectionPipelineReady = true;
    availability.diffuseGiPipelineReady = true;
    availability.pathPipelineReady = true;
    availability.rasterSurfaceReady = true;
    availability.experimentalFeaturesEnabled = true;
    return availability;
}

renderer::RenderModeRequest HybridRequest()
{
    renderer::RenderModeRequest request;
    request.mode = renderer::RenderMode::HYBRID;
    request.rayShadow = true;
    request.rayReflection = true;
    request.rayDiffuseGi = true;
    return request;
}

renderer::RenderModeRequest PathRequest(renderer::PathTracingProfile profile)
{
    renderer::RenderModeRequest request;
    request.mode = renderer::RenderMode::PATH_TRACING;
    request.pathProfile = profile;
    return request;
}

void ExpectRequestUnchanged(const renderer::RenderModeRequest& request,
                            const renderer::RenderModeRequest& saved)
{
    EXPECT_EQ(request.mode, saved.mode);
    EXPECT_EQ(request.pathProfile, saved.pathProfile);
    EXPECT_EQ(request.rayShadow, saved.rayShadow);
    EXPECT_EQ(request.rayReflection, saved.rayReflection);
    EXPECT_EQ(request.rayDiffuseGi, saved.rayDiffuseGi);
}

/// @brief Developer gate disables every ray mode without changing the request.
TEST_F(RayRenderPlanResolverTest, DeveloperGateDisablesEveryRayModeWithoutChangingTheRequest)
{
    EXPECT_FALSE(renderer::RayTracingAvailability{}.experimentalFeaturesEnabled);
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.experimentalFeaturesEnabled = false;
    for (auto request : { HybridRequest(), PathRequest(renderer::PathTracingProfile::REFERENCE),
                         PathRequest(renderer::PathTracingProfile::GAME) }) {
        request.rayShadow = true;
        request.rayReflection = true;
        request.rayDiffuseGi = true;
        const auto saved = request;
        const auto plan = ResolvePlan(settings, request, RayCapabilities(),
            CoveredScene(), availability);
        ASSERT_TRUE(plan.IsValid());
        EXPECT_EQ(plan.requestedMode, saved.mode);
        EXPECT_EQ(plan.pathProfile, saved.pathProfile);
        EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(plan.primaryVisibility, renderer::PrimaryVisibility::RASTER);
        EXPECT_EQ(plan.rayExecution, renderer::RayExecution::NONE);
        EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::DEVELOPER_MODE_REQUIRED);
        EXPECT_FALSE(plan.NeedsRayScene());
        EXPECT_FALSE(plan.shadow.enabled);
        EXPECT_FALSE(plan.reflection.enabled);
        EXPECT_FALSE(plan.diffuseGi.enabled);
        ExpectRequestUnchanged(request, saved);
    }
}

/// @brief Developer gate keeps its reason when raster fallback is unavailable.
TEST_F(RayRenderPlanResolverTest, DeveloperGateKeepsItsReasonWhenRasterFallbackIsUnavailable)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.experimentalFeaturesEnabled = false;
    availability.rasterPipelineReady = false;
    for (const auto request : { HybridRequest(), PathRequest(renderer::PathTracingProfile::REFERENCE),
                               PathRequest(renderer::PathTracingProfile::GAME) }) {
        const auto plan = ResolvePlan(settings, request, RayCapabilities(),
            CoveredScene(), availability);
        EXPECT_FALSE(plan.IsValid());
        EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::DEVELOPER_MODE_REQUIRED);
        EXPECT_EQ(plan.failureReason, renderer::RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE);
        EXPECT_EQ(plan.rayExecution, renderer::RayExecution::NONE);
        EXPECT_FALSE(plan.NeedsRayScene());
        EXPECT_FALSE(plan.shadow.enabled);
        EXPECT_FALSE(plan.reflection.enabled);
        EXPECT_FALSE(plan.diffuseGi.enabled);
    }
}

/// @brief Checks developer permission resumes the same saved ray request.
TEST_F(RayRenderPlanResolverTest, DeveloperPermissionResumesTheSameSavedRayRequest)
{
    renderer::RenderSettings settings;
    for (const auto request : { HybridRequest(), PathRequest(renderer::PathTracingProfile::REFERENCE),
                               PathRequest(renderer::PathTracingProfile::GAME) }) {
        auto availability = PreparedResources();
        for (const bool enabled : { false, true, false }) {
            availability.experimentalFeaturesEnabled = enabled;
            const auto plan = ResolvePlan(settings, request, RayCapabilities(),
                CoveredScene(), availability);
            ASSERT_TRUE(plan.IsValid());
            EXPECT_EQ(plan.requestedMode, request.mode);
            EXPECT_EQ(plan.pathProfile, request.pathProfile);
            EXPECT_EQ(plan.effectiveMode, enabled ? request.mode : renderer::RenderMode::RASTER);
            EXPECT_EQ(plan.fallbackReason, enabled ? renderer::RenderPlanReason::NONE
                : renderer::RenderPlanReason::DEVELOPER_MODE_REQUIRED);
            EXPECT_EQ(plan.NeedsRayScene(), enabled);
        }
    }
}

/// @brief Unprepared output never publishes a valid plan.
TEST_F(RayRenderPlanResolverTest, UnpreparedOutputNeverPublishesAValidPlan)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.outputsReady = false;
    for (const auto request : { renderer::RenderModeRequest{}, HybridRequest(),
                               PathRequest(renderer::PathTracingProfile::REFERENCE) }) {
        const auto plan = ResolvePlan(settings, request, RayCapabilities(),
            CoveredScene(), availability);
        EXPECT_FALSE(plan.IsValid());
        EXPECT_EQ(plan.failureReason, renderer::RenderPlanReason::REQUIRED_OUTPUT_UNAVAILABLE);
        EXPECT_FALSE(plan.NeedsRayScene());
        EXPECT_FALSE(plan.shadow.enabled);
    }
}

/// @brief Raster does not demand ray resources even with saved effect requests.
TEST_F(RayRenderPlanResolverTest, RasterDoesNotDemandRayResourcesEvenWithSavedEffectRequests)
{
    renderer::RenderSettings settings;
    auto request = HybridRequest();
    request.mode = renderer::RenderMode::RASTER;
    for (const auto pipeline : { renderer::RenderingPipeline::Forward,
                                renderer::RenderingPipeline::ForwardPlus,
                                renderer::RenderingPipeline::Deferred,
                                renderer::RenderingPipeline::DeferredPlus }) {
        settings.plan.pipeline = pipeline;
        auto availability = PreparedResources();
        availability.experimentalFeaturesEnabled = false;
        availability.raySceneReady = false;
        const auto plan = ResolvePlan(settings, request, {}, {}, availability);
        EXPECT_TRUE(plan.IsValid());
        EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(plan.rasterPlan.UsesDeferredLighting(), settings.UsesGBuffer());
        EXPECT_EQ(plan.clusteredLighting, settings.UsesClusteredLighting());
        EXPECT_EQ(plan.primaryVisibility, renderer::PrimaryVisibility::RASTER);
        EXPECT_EQ(plan.rayExecution, renderer::RayExecution::NONE);
        EXPECT_FALSE(plan.NeedsRayScene());
        EXPECT_FALSE(plan.shadow.enabled);
        EXPECT_FALSE(plan.reflection.enabled);
        EXPECT_FALSE(plan.diffuseGi.enabled);
    }
}

/// @brief Ray pipeline support does not substitute for inline support.
TEST_F(RayRenderPlanResolverTest, RayPipelineSupportDoesNotSubstituteForInlineSupport)
{
    renderer::RenderSettings settings;
    const renderer::GraphicsCapabilities tierOneOnly{ true, false, true };
    const auto request = HybridRequest();
    const auto plan = ResolvePlan(settings, request, tierOneOnly,
        CoveredScene(), PreparedResources());
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.requestedMode, renderer::RenderMode::HYBRID);
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::INLINE_RAY_QUERY_UNAVAILABLE);
    EXPECT_EQ(plan.shadow.fallbackReason, plan.fallbackReason);
    EXPECT_EQ(plan.reflection.fallbackReason, plan.fallbackReason);
    EXPECT_FALSE(plan.NeedsRayScene());
    EXPECT_TRUE(request.rayShadow);
    EXPECT_EQ(request.mode, renderer::RenderMode::HYBRID);
}

/// @brief Initial ray materials require bindless in addition to inline.
TEST_F(RayRenderPlanResolverTest, InitialRayMaterialsRequireBindlessInAdditionToInline)
{
    renderer::RenderSettings settings;
    auto capabilities = RayCapabilities();
    capabilities.bindless = false;
    const auto plan = ResolvePlan(settings, HybridRequest(), capabilities,
        CoveredScene(), PreparedResources());
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::BINDLESS_UNAVAILABLE);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Coverage and pipeline failures are isolated by effect.
TEST_F(RayRenderPlanResolverTest, CoverageAndPipelineFailuresAreIsolatedByEffect)
{
    renderer::RenderSettings settings;
    auto coverage = CoveredScene();
    coverage.reflection = false;
    auto availability = PreparedResources();
    availability.diffuseGiPipelineReady = false;
    const auto plan = ResolvePlan(settings, HybridRequest(), RayCapabilities(),
        coverage, availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::HYBRID);
    EXPECT_TRUE(plan.shadow.enabled);
    EXPECT_FALSE(plan.reflection.enabled);
    EXPECT_FALSE(plan.diffuseGi.enabled);
    EXPECT_EQ(plan.reflection.fallbackReason, renderer::RenderPlanReason::RAY_COVERAGE_INCOMPLETE);
    EXPECT_EQ(plan.diffuseGi.fallbackReason, renderer::RenderPlanReason::RAY_PIPELINE_UNAVAILABLE);
    EXPECT_TRUE(plan.NeedsRayScene());
}

/// @brief Missing shared ray scene disables every ray consumer.
TEST_F(RayRenderPlanResolverTest, MissingSharedRaySceneDisablesEveryRayConsumer)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.raySceneReady = false;
    const auto plan = ResolvePlan(settings, HybridRequest(), RayCapabilities(),
        CoveredScene(), availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RAY_SCENE_UNAVAILABLE);
    EXPECT_FALSE(plan.shadow.enabled);
    EXPECT_FALSE(plan.reflection.enabled);
    EXPECT_FALSE(plan.diffuseGi.enabled);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Hybrid without requested effects keeps raster and no ray demand.
TEST_F(RayRenderPlanResolverTest, HybridWithoutRequestedEffectsKeepsRasterAndNoRayDemand)
{
    renderer::RenderSettings settings;
    renderer::RenderModeRequest request;
    request.mode = renderer::RenderMode::HYBRID;
    const auto plan = ResolvePlan(settings, request, RayCapabilities(),
        CoveredScene(), PreparedResources());
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::NO_RAY_EFFECT_REQUESTED);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Unprepared hybrid pipelines do not create any ray demand.
TEST_F(RayRenderPlanResolverTest, UnpreparedHybridPipelinesDoNotCreateAnyRayDemand)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.shadowPipelineReady = false;
    availability.reflectionPipelineReady = false;
    availability.diffuseGiPipelineReady = false;
    const auto plan = ResolvePlan(settings, HybridRequest(), RayCapabilities(),
        CoveredScene(), availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RAY_PIPELINE_UNAVAILABLE);
    EXPECT_FALSE(plan.NeedsRayScene());
    EXPECT_FALSE(plan.shadow.enabled);
    EXPECT_FALSE(plan.reflection.enabled);
    EXPECT_FALSE(plan.diffuseGi.enabled);
}

/// @brief Missing cluster resources do not change deferred primary visibility.
TEST_F(RayRenderPlanResolverTest, MissingClusterResourcesDoNotChangeDeferredPrimaryVisibility)
{
    renderer::RenderSettings settings;
    settings.plan.pipeline = renderer::RenderingPipeline::DeferredPlus;
    auto availability = PreparedResources();
    availability.clusteredLightingReady = false;
    const auto plan = ResolvePlan(settings, {}, {}, {}, availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_TRUE(plan.rasterPlan.UsesDeferredLighting());
    EXPECT_FALSE(plan.clusteredLighting);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Checks hybrid needs its raster primary pipeline.
TEST_F(RayRenderPlanResolverTest, HybridNeedsItsRasterPrimaryPipeline)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.rasterPipelineReady = false;
    const auto plan = ResolvePlan(settings, HybridRequest(), RayCapabilities(),
        CoveredScene(), availability);
    EXPECT_FALSE(plan.IsValid());
    EXPECT_EQ(plan.failureReason, renderer::RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Reference uses camera rays without a deferred primary surface.
TEST_F(RayRenderPlanResolverTest, ReferenceUsesCameraRaysWithoutADeferredPrimarySurface)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.rasterSurfaceReady = false;
    availability.rasterPipelineReady = false;
    availability.opaque = {};
    const auto plan = ResolvePlan(settings,
        PathRequest(renderer::PathTracingProfile::REFERENCE), RayCapabilities(),
        CoveredScene(), availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::PATH_TRACING);
    EXPECT_EQ(plan.primaryVisibility, renderer::PrimaryVisibility::CAMERA_RAY);
    EXPECT_TRUE(plan.NeedsRayScene());
    EXPECT_FALSE(plan.shadow.enabled);
    EXPECT_FALSE(plan.reflection.enabled);
    EXPECT_FALSE(plan.diffuseGi.enabled);
}

/// @brief Game path uses dedicated complete raster surface inputs.
TEST_F(RayRenderPlanResolverTest, GamePathUsesDedicatedCompleteRasterSurfaceInputs)
{
    renderer::RenderSettings settings;
    const auto request = PathRequest(renderer::PathTracingProfile::GAME);
    auto availability = PreparedResources();
    for (const auto pipeline : { renderer::RenderingPipeline::Forward,
                                renderer::RenderingPipeline::ForwardPlus,
                                renderer::RenderingPipeline::Deferred,
                                renderer::RenderingPipeline::DeferredPlus }) {
        settings.plan.pipeline = pipeline;
        const auto plan = ResolvePlan(settings, request, RayCapabilities(),
            CoveredScene(), availability);
        EXPECT_TRUE(plan.IsValid());
        EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::PATH_TRACING);
        EXPECT_EQ(plan.rasterPlan.path, renderer::OpaqueRenderPath::DEFERRED);
        EXPECT_EQ(plan.primaryVisibility, renderer::PrimaryVisibility::RASTER);
    }
    availability.rasterSurfaceReady = false;
    const auto missingSurface = ResolvePlan(settings, request, RayCapabilities(),
        CoveredScene(), availability);
    EXPECT_EQ(missingSurface.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(missingSurface.fallbackReason, renderer::RenderPlanReason::RASTER_SURFACE_UNAVAILABLE);
    EXPECT_FALSE(missingSurface.NeedsRayScene());
}

/// @brief Game dedicated surface does not require deferred direct lighting.
TEST_F(RayRenderPlanResolverTest, GameDedicatedSurfaceDoesNotRequireDeferredDirectLighting)
{
    renderer::RenderSettings settings;
    settings.plan.pipeline = renderer::RenderingPipeline::Deferred;
    settings.ssr.enabled = true;
    auto availability = PreparedResources();
    availability.opaque.deferredLighting = false;
    const auto plan = ResolvePlan(settings,
        PathRequest(renderer::PathTracingProfile::GAME), RayCapabilities(), CoveredScene(), availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.rasterPlan.path, renderer::OpaqueRenderPath::DEFERRED);
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::PATH_TRACING);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::NONE);
    EXPECT_TRUE(plan.NeedsRayScene());
}

/// @brief Path coverage failure does not leave some ray effects active.
TEST_F(RayRenderPlanResolverTest, PathCoverageFailureDoesNotLeaveSomeRayEffectsActive)
{
    renderer::RenderSettings settings;
    auto request = PathRequest(renderer::PathTracingProfile::REFERENCE);
    request.rayShadow = true;
    request.rayReflection = true;
    auto coverage = CoveredScene();
    coverage.path = false;
    const auto plan = ResolvePlan(settings, request, RayCapabilities(),
        coverage, PreparedResources());
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RAY_COVERAGE_INCOMPLETE);
    EXPECT_FALSE(plan.shadow.enabled);
    EXPECT_FALSE(plan.reflection.enabled);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Hardware and coverage alone do not enable an unprepared path pipeline.
TEST_F(RayRenderPlanResolverTest, HardwareAndCoverageAloneDoNotEnableAnUnpreparedPathPipeline)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.pathPipelineReady = false;
    const auto plan = ResolvePlan(settings,
        PathRequest(renderer::PathTracingProfile::REFERENCE), RayCapabilities(), CoveredScene(), availability);
    EXPECT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RAY_PIPELINE_UNAVAILABLE);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Missing fallback resources keep the original reason and fail the frame.
TEST_F(RayRenderPlanResolverTest, MissingFallbackResourcesKeepTheOriginalReasonAndFailTheFrame)
{
    renderer::RenderSettings settings;
    auto availability = PreparedResources();
    availability.pathPipelineReady = false;
    availability.rasterPipelineReady = false;
    const auto plan = ResolvePlan(settings,
        PathRequest(renderer::PathTracingProfile::REFERENCE), RayCapabilities(), CoveredScene(), availability);
    EXPECT_FALSE(plan.IsValid());
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RAY_PIPELINE_UNAVAILABLE);
    EXPECT_EQ(plan.failureReason, renderer::RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE);
    EXPECT_FALSE(plan.NeedsRayScene());
}

/// @brief Invalid modes and profiles resolve to prepared raster.
TEST_F(RayRenderPlanResolverTest, InvalidModesAndProfilesResolveToPreparedRaster)
{
    renderer::RenderSettings settings;
    auto request = HybridRequest();
    request.mode = static_cast<renderer::RenderMode>(255);
    const auto invalidMode = ResolvePlan(settings, request, RayCapabilities(),
        CoveredScene(), PreparedResources());
    EXPECT_TRUE(invalidMode.IsValid());
    EXPECT_EQ(invalidMode.fallbackReason, renderer::RenderPlanReason::INVALID_REQUEST);
    EXPECT_FALSE(invalidMode.NeedsRayScene());
    request = PathRequest(static_cast<renderer::PathTracingProfile>(255));
    const auto invalidProfile = ResolvePlan(settings, request, RayCapabilities(),
        CoveredScene(), PreparedResources());
    EXPECT_TRUE(invalidProfile.IsValid());
    EXPECT_EQ(invalidProfile.fallbackReason, renderer::RenderPlanReason::INVALID_REQUEST);
    EXPECT_FALSE(invalidProfile.NeedsRayScene());
}

}
}
