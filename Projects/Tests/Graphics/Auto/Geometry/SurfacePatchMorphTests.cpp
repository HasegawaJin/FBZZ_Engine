/// @file    SurfacePatchMorphTests.cpp
/// @brief   階層 center-fan モーフの密度係数と移動範囲を検証する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Renderer/Geometry/SurfacePatchMorph.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cmath>
#include <cstdint>

namespace fbzz::tests {
namespace {

class SurfacePatchMorphTest : public testkit::Fixture {};

renderer::SurfacePatchSurface MorphSurface()
{
    renderer::SurfacePatchSurface surface;
    surface.localMin = {-2.0f, -2.0f};
    surface.localMax = {2.0f, 2.0f};
    return surface;
}

/// @brief Mirrored nonuniform world scales use positive world cell widths.
TEST_F(SurfacePatchMorphTest, MirroredNonuniformWorldScalesUsePositiveWorldCellWidths)
{
    auto positive = MorphSurface();
    auto mirrored = positive;
    positive.worldMatrix.m[0][0] = 2.0f;
    positive.worldMatrix.m[1][1] = 3.0f;
    positive.worldMatrix.m[2][2] = 0.5f;
    mirrored.worldMatrix.m[0][0] = -2.0f;
    mirrored.worldMatrix.m[1][1] = -3.0f;
    mirrored.worldMatrix.m[2][2] = 0.5f;
    positive.worldMatrix.m[0][3] = mirrored.worldMatrix.m[0][3] = 7.0f;
    positive.worldMatrix.m[1][3] = mirrored.worldMatrix.m[1][3] = 5.0f;
    positive.worldMatrix.m[2][3] = mirrored.worldMatrix.m[2][3] = -4.0f;
    const auto positivePoint = positive.worldMatrix * math::Vector4{0.25f, 0.0f, -0.5f, 1.0f};
    const auto mirroredPoint = mirrored.worldMatrix * math::Vector4{-0.25f, 0.0f, -0.5f, 1.0f};
    const math::Vector3 positiveWorld{positivePoint.x, positivePoint.y, positivePoint.z};
    const math::Vector3 mirroredWorld{mirroredPoint.x, mirroredPoint.y, mirroredPoint.z};
    renderer::SurfacePatchLodSettings settings;
    settings.morphEnabled = true;
    renderer::SurfacePatchView view;
    view.cameraPosition = {0.0f, 0.0f, -30.0f};
    view.projectionScalePixels = 18.0f;
    for (uint32_t level = 0; level < 3u; ++level) {
        const float parentScale = std::ldexp(1.0f, static_cast<int>(level + 1u));
        float positiveAlpha = 0.0f, mirroredAlpha = 0.0f;
        ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha(positiveWorld,
            math::Vector2{2.0f, 0.5f} * parentScale, settings, view, positiveAlpha));
        ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha(mirroredWorld,
            math::Vector2{2.0f, 0.5f} * parentScale, settings, view, mirroredAlpha));
        EXPECT_FLOAT_EQ(positiveAlpha, mirroredAlpha);
    }
}

/// @brief Near metric and orthographic density are continuous.
TEST_F(SurfacePatchMorphTest, NearMetricAndOrthographicDensityAreContinuous)
{
    renderer::SurfacePatchLodSettings settings;
    settings.morphEnabled = true;
    settings.nearDistance = 10.0f;
    settings.nearCellSize = 3.5f;
    renderer::SurfacePatchView view;
    view.orthographic = true;
    view.projectionScalePixels = 0.001f;
    float inside = 0.0f, before = 0.0f, after = 0.0f, distant = 0.0f;
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 9.99f}, {4.0f, 4.0f},
        settings, view, inside));
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 10.0f}, {4.0f, 4.0f},
        settings, view, before));
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 10.01f}, {4.0f, 4.0f},
        settings, view, after));
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 100.0f}, {4.0f, 4.0f},
        settings, view, distant));
    EXPECT_NEAR(inside, before, 0.001f);
    EXPECT_NEAR(before, after, 0.001f);
    settings.nearDistance = 0.0f;
    settings.targetCellPixels = 1.0f;
    view.projectionScalePixels = 0.375f;
    float orthographicNear = 0.0f, orthographicFar = 0.0f;
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 0.0f}, {2.0f, 3.0f},
        settings, view, orthographicNear));
    ASSERT_TRUE(renderer::ComputeSurfacePatchMorphAlpha({0.0f, 0.0f, 100.0f}, {2.0f, 3.0f},
        settings, view, orthographicFar));
    EXPECT_FLOAT_EQ(orthographicNear, orthographicFar);
    EXPECT_GE(distant, before);
}

/// @brief Budget limited selection keeps full coverage and reports quality limit.
TEST_F(SurfacePatchMorphTest, BudgetLimitedSelectionKeepsFullCoverageAndReportsQualityLimit)
{
    auto surface = MorphSurface();
    renderer::SurfacePatchLodSettings settings;
    settings.morphEnabled = true;
    settings.cellsPerPatch = 2;
    settings.maxDepth = 8;
    settings.maxPatches = 1;
    settings.targetCellPixels = 0.01f;
    settings.nearDistance = 0.0f;
    renderer::SurfacePatchView view;
    view.orthographic = true;
    view.projectionScalePixels = 100.0f;
    renderer::SurfacePatchSelection selection;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, selection));
    ASSERT_EQ(selection.patches.size(), 1u);
    EXPECT_TRUE(selection.qualityLimited);
    EXPECT_FLOAT_EQ(selection.patches.front().uvMin.x, 0.0f);
    EXPECT_FLOAT_EQ(selection.patches.front().uvMin.y, 0.0f);
    EXPECT_FLOAT_EQ(selection.patches.front().uvMax.x, 1.0f);
    EXPECT_FLOAT_EQ(selection.patches.front().uvMax.y, 1.0f);
}

/// @brief Morph bounds contain parent map motion.
TEST_F(SurfacePatchMorphTest, MorphBoundsContainParentMapMotion)
{
    auto surface = MorphSurface();
    renderer::SurfacePatchLodSettings settings;
    settings.morphEnabled = true;
    settings.cellsPerPatch = 2;
    settings.maxDepth = 2;
    settings.maxPatches = 64;
    settings.targetCellPixels = 0.5f;
    settings.nearDistance = 0.0f;
    renderer::SurfacePatchView view;
    view.orthographic = true;
    view.projectionScalePixels = 1.0f;
    renderer::SurfacePatchSelection selection;
    ASSERT_TRUE(renderer::SelectSurfacePatches(surface, settings, view, selection));
    ASSERT_FALSE(selection.patches.empty());
    for (const auto& patch : selection.patches) {
        EXPECT_LE(patch.aabbMin.x, patch.localMin.x - 4.0f);
        EXPECT_GE(patch.aabbMax.x, patch.localMax.x + 4.0f);
        EXPECT_LE(patch.aabbMin.z, patch.localMin.y - 4.0f);
        EXPECT_GE(patch.aabbMax.z, patch.localMax.y + 4.0f);
    }
}

}
} /// @note namespace fbzz::tests
