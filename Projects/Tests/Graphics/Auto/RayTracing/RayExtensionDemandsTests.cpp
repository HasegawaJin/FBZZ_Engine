/// @file    RayExtensionDemandsTests.cpp
/// @brief   RT 拡張が通常経路へ求める要求 (スキニング出力の保持・プローブ捕捉の予算) を、描画方式と許可から決める契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Frame/Passes/Context/RenderExtensionDemands.hpp>
#include <Graphics/Features/RayTracing/RayTracingRenderExtension.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::tests {
namespace {

class RayExtensionDemandsTest : public testkit::Fixture {};

/// @brief An empty demand asks nothing of the normal path.
TEST_F(RayExtensionDemandsTest, DefaultDemandsAskNothing)
{
    const renderer::RenderExtensionDemands demands;
    EXPECT_FALSE(demands.keepsAllSkinningOutputs);
    EXPECT_FALSE(demands.boundsProbeCapture);
}

/// @brief Without the session permission no mode or view demands anything.
TEST_F(RayExtensionDemandsTest, WithoutThePermissionNothingIsDemanded)
{
    renderer::RenderSettings settings;
    for (const auto mode : { renderer::RenderMode::RASTER, renderer::RenderMode::HYBRID,
                            renderer::RenderMode::PATH_TRACING }) {
        settings.modeRequest.mode = mode;
        for (const auto view : { renderer::ViewMode::Lit, renderer::ViewMode::RayHitDistance }) {
            settings.plan.viewMode = view;
            const auto demands = renderer::RayTracingExtensionDemands(false, settings);
            EXPECT_FALSE(demands.keepsAllSkinningOutputs);
            EXPECT_FALSE(demands.boundsProbeCapture);
        }
    }
}

/// @brief Raster with a normal view demands nothing even when the permission is on.
TEST_F(RayExtensionDemandsTest, RasterWithANormalViewDemandsNothing)
{
    renderer::RenderSettings settings;
    settings.modeRequest.mode = renderer::RenderMode::RASTER;
    settings.plan.viewMode = renderer::ViewMode::Lit;
    const auto demands = renderer::RayTracingExtensionDemands(true, settings);
    EXPECT_FALSE(demands.keepsAllSkinningOutputs);
    EXPECT_FALSE(demands.boundsProbeCapture);
}

/// @brief Hybrid keeps every skinning output and bounds the probe capture.
TEST_F(RayExtensionDemandsTest, HybridKeepsSkinningOutputsAndBoundsTheProbeCapture)
{
    renderer::RenderSettings settings;
    settings.modeRequest.mode = renderer::RenderMode::HYBRID;
    const auto demands = renderer::RayTracingExtensionDemands(true, settings);
    EXPECT_TRUE(demands.keepsAllSkinningOutputs);
    EXPECT_TRUE(demands.boundsProbeCapture);
}

/// @brief Path tracing keeps every skinning output but does not bound the probe capture.
TEST_F(RayExtensionDemandsTest, PathTracingKeepsSkinningOutputsWithoutBoundingTheProbeCapture)
{
    renderer::RenderSettings settings;
    settings.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
    const auto demands = renderer::RayTracingExtensionDemands(true, settings);
    EXPECT_TRUE(demands.keepsAllSkinningOutputs);
    EXPECT_FALSE(demands.boundsProbeCapture);
}

/// @brief Ray debug views keep skinning outputs even in raster mode.
TEST_F(RayExtensionDemandsTest, RayDebugViewsKeepSkinningOutputsInRasterMode)
{
    renderer::RenderSettings settings;
    settings.modeRequest.mode = renderer::RenderMode::RASTER;
    for (const auto view : { renderer::ViewMode::RayHitDistance, renderer::ViewMode::RayGeometricNormal,
                            renderer::ViewMode::RayInstanceId }) {
        settings.plan.viewMode = view;
        const auto demands = renderer::RayTracingExtensionDemands(true, settings);
        EXPECT_TRUE(demands.keepsAllSkinningOutputs);
        EXPECT_FALSE(demands.boundsProbeCapture);
    }
}

}
}
