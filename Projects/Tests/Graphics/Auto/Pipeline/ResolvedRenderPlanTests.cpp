/// @file    ResolvedRenderPlanTests.cpp
/// @brief   通常経路の描画計画の解決を検証する。拡張が無いとき RASTER 以外の方式は RASTER へ戻り、理由を返す。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#include <TestKit/TestKit.hpp>
#include <Graphics/Features/Pipeline/View/ResolvedRenderPlan.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <cstring>

namespace fbzz::tests {
namespace {

class ResolvedRenderPlanTest : public testkit::Fixture {};

renderer::RenderAvailability PreparedRaster()
{
    renderer::RenderAvailability availability;
    availability.outputsReady = true;
    availability.rasterPipelineReady = true;
    availability.opaque = { true, true, true };
    availability.clusteredLightingReady = true;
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

/// @brief 呼ばれた回数を数え、設定した結果を返すテスト用の解決の入口。
class RecordingResolver final : public renderer::IRenderModeResolver {
public:
    [[nodiscard]] bool Resolve(const renderer::RenderModeRequest& request, renderer::ResolvedRenderPlan& plan) const override
    {
        ++m_calls;
        if (!claims) {
            return false;
        }
        plan.effectiveMode = request.mode;
        plan.failureReason = renderer::RenderPlanReason::NONE;
        return true;
    }

    bool claims = false; ///< 描画方式を引き受けるか。
    mutable int m_calls = 0; ///< Resolve が呼ばれた回数。
};

/// @brief Hybrid and path tracing fall back to raster with a reason when no extension is registered.
TEST_F(ResolvedRenderPlanTest, HybridAndPathTracingFallBackToRasterWhenNoExtensionIsRegistered)
{
    renderer::RenderSettings settings;
    for (const auto request : { HybridRequest(), PathRequest(renderer::PathTracingProfile::REFERENCE),
                               PathRequest(renderer::PathTracingProfile::GAME) }) {
        const auto saved = request;
        const auto plan = renderer::ResolveRenderPlan(settings, request, PreparedRaster());
        ASSERT_TRUE(plan.IsValid());
        EXPECT_EQ(plan.requestedMode, saved.mode);
        EXPECT_EQ(plan.pathProfile, saved.pathProfile);
        EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
        EXPECT_EQ(plan.primaryVisibility, renderer::PrimaryVisibility::RASTER);
        EXPECT_EQ(plan.rayExecution, renderer::RayExecution::NONE);
        EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE);
        EXPECT_NE(std::strlen(renderer::DescribeRenderPlanReason(plan.fallbackReason)), 0u);
        EXPECT_FALSE(plan.NeedsRayScene());
        EXPECT_FALSE(plan.shadow.enabled);
        EXPECT_FALSE(plan.reflection.enabled);
        EXPECT_FALSE(plan.diffuseGi.enabled);
        EXPECT_EQ(request.mode, saved.mode);
        EXPECT_EQ(request.rayShadow, saved.rayShadow);
        EXPECT_EQ(request.rayReflection, saved.rayReflection);
        EXPECT_EQ(request.rayDiffuseGi, saved.rayDiffuseGi);
    }
}

/// @brief The raster plan survives the fallback so the fallback target renders as a normal raster view.
TEST_F(ResolvedRenderPlanTest, TheRasterPlanSurvivesTheFallback)
{
    renderer::RenderSettings settings;
    for (const auto pipeline : { renderer::RenderingPipeline::Forward,
                                renderer::RenderingPipeline::ForwardPlus,
                                renderer::RenderingPipeline::Deferred,
                                renderer::RenderingPipeline::DeferredPlus }) {
        settings.plan.pipeline = pipeline;
        const auto plan = renderer::ResolveRenderPlan(settings, HybridRequest(), PreparedRaster());
        ASSERT_TRUE(plan.IsValid());
        EXPECT_EQ(plan.rasterPlan.UsesDeferredLighting(), settings.UsesGBuffer());
        EXPECT_EQ(plan.clusteredLighting, settings.UsesClusteredLighting());
    }
}

/// @brief The fallback keeps its reason when the raster pipeline is also unavailable.
TEST_F(ResolvedRenderPlanTest, TheFallbackKeepsItsReasonWhenTheRasterPipelineIsUnavailable)
{
    renderer::RenderSettings settings;
    auto availability = PreparedRaster();
    availability.rasterPipelineReady = false;
    for (const auto request : { HybridRequest(), PathRequest(renderer::PathTracingProfile::REFERENCE) }) {
        const auto plan = renderer::ResolveRenderPlan(settings, request, availability);
        EXPECT_FALSE(plan.IsValid());
        EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE);
        EXPECT_EQ(plan.failureReason, renderer::RenderPlanReason::RASTER_PIPELINE_UNAVAILABLE);
        EXPECT_FALSE(plan.NeedsRayScene());
    }
}

/// @brief A resolver that declines gives the same raster fallback as no resolver.
TEST_F(ResolvedRenderPlanTest, AResolverThatDeclinesGivesTheSameRasterFallback)
{
    renderer::RenderSettings settings;
    RecordingResolver resolver;
    resolver.claims = false;
    const auto plan = renderer::ResolveRenderPlan(settings, HybridRequest(), PreparedRaster(), &resolver);
    EXPECT_EQ(resolver.m_calls, 1);
    ASSERT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::RENDER_MODE_EXTENSION_UNAVAILABLE);
}

/// @brief A resolver that claims the mode owns the result.
TEST_F(ResolvedRenderPlanTest, AResolverThatClaimsTheModeOwnsTheResult)
{
    renderer::RenderSettings settings;
    RecordingResolver resolver;
    resolver.claims = true;
    const auto plan = renderer::ResolveRenderPlan(settings, HybridRequest(), PreparedRaster(), &resolver);
    EXPECT_EQ(resolver.m_calls, 1);
    ASSERT_TRUE(plan.IsValid());
    EXPECT_EQ(plan.requestedMode, renderer::RenderMode::HYBRID);
    EXPECT_EQ(plan.effectiveMode, renderer::RenderMode::HYBRID);
    EXPECT_EQ(plan.fallbackReason, renderer::RenderPlanReason::NONE);
}

/// @brief Raster, invalid requests and unprepared outputs never reach the resolver.
TEST_F(ResolvedRenderPlanTest, RasterInvalidRequestsAndUnpreparedOutputsNeverReachTheResolver)
{
    renderer::RenderSettings settings;
    RecordingResolver resolver;
    resolver.claims = true;

    const auto raster = renderer::ResolveRenderPlan(settings, renderer::RenderModeRequest{}, PreparedRaster(), &resolver);
    EXPECT_TRUE(raster.IsValid());
    EXPECT_EQ(raster.effectiveMode, renderer::RenderMode::RASTER);
    EXPECT_EQ(raster.fallbackReason, renderer::RenderPlanReason::NONE);

    auto invalid = HybridRequest();
    invalid.mode = static_cast<renderer::RenderMode>(99);
    const auto invalidPlan = renderer::ResolveRenderPlan(settings, invalid, PreparedRaster(), &resolver);
    EXPECT_TRUE(invalidPlan.IsValid());
    EXPECT_EQ(invalidPlan.fallbackReason, renderer::RenderPlanReason::INVALID_REQUEST);

    auto unprepared = PreparedRaster();
    unprepared.outputsReady = false;
    const auto unpreparedPlan = renderer::ResolveRenderPlan(settings, HybridRequest(), unprepared, &resolver);
    EXPECT_FALSE(unpreparedPlan.IsValid());
    EXPECT_EQ(unpreparedPlan.failureReason, renderer::RenderPlanReason::REQUIRED_OUTPUT_UNAVAILABLE);

    EXPECT_EQ(resolver.m_calls, 0);
}

} // namespace
} // namespace fbzz::tests
