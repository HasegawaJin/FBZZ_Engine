/// @file    FlipbookMotionVectorEncodingTests.cpp
/// @brief   MV アトラスの保存値の規約を固定する。
/// @author  Hasegawa Jin
/// @date    2026-09-11
///
/// 符号や単位を取り違えても «補間がやや濁る» だけで何も落ちない (旧生成器は両方逆だった)。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectorEncoding.hpp>
#include <Engine/Scene/Components/Particles/ParticleColorSpace.hpp>

#include <vector>

namespace fbzz::tests {
namespace {

class FlipbookMotionVectorEncodingTest : public testkit::EngineFixture {};

} // namespace

/// @brief Zero motion encodes to mid grey.
TEST_F(FlipbookMotionVectorEncodingTest, ZeroMotionEncodesToMidGrey)
{
    const asset::EncodedMotionVector encoded = asset::EncodeMotionVector({ 0.0f, 0.0f }, 0.02f);

    EXPECT_EQ(encoded.r, 128);
    EXPECT_EQ(encoded.g, 128);
}

/// @brief Recommended strength is the largest axis magnitude.
TEST_F(FlipbookMotionVectorEncodingTest, RecommendedStrengthIsTheLargestAxisMagnitude)
{
    const std::vector<math::Vector2> displacements = { { 0.01f, -0.03f }, { 0.02f, 0.0f } };
    const std::vector<math::Vector2> still = { { 0.0f, 0.0f } };

    EXPECT_NEAR(asset::ComputeRecommendedStrength(displacements, 0.001f), 0.03f, testkit::kTolerance);
    EXPECT_NEAR(asset::ComputeRecommendedStrength(still, 0.001f), 0.001f, testkit::kTolerance);
}

/// @brief Displacement converts per axis for non-square atlas.
TEST_F(FlipbookMotionVectorEncodingTest, DisplacementConvertsPerAxisForNonSquareAtlas)
{
    const asset::FlipbookGrid grid = asset::ComputeFlipbookGrid(32, 8);

    const math::Vector2 fromPixels = asset::PixelToAtlasUv(8.0f, 8.0f, 1024, 512);
    const math::Vector2 fromTile = asset::TileUvToAtlasUv({ 0.5f, 0.5f }, grid);

    EXPECT_VEC2_NEAR(fromPixels, (math::Vector2{ 8.0f / 1024.0f, 8.0f / 512.0f }), testkit::kTolerance);
    EXPECT_EQ(grid.rows, 4);
    EXPECT_VEC2_NEAR(fromTile, (math::Vector2{ 0.5f / 8.0f, 0.5f / 4.0f }), testkit::kTolerance);
}

/// @brief Grid matches the atlas baker layout rule.
TEST_F(FlipbookMotionVectorEncodingTest, GridMatchesTheAtlasBakerLayoutRule)
{
    const asset::FlipbookGrid square = asset::ComputeFlipbookGrid(64, 0);
    const asset::FlipbookGrid ragged = asset::ComputeFlipbookGrid(50, 0);
    const asset::FlipbookGrid fixed = asset::ComputeFlipbookGrid(10, 4);
    const asset::FlipbookGrid clamped = asset::ComputeFlipbookGrid(3, 8);

    EXPECT_EQ(square.columns, 8);
    EXPECT_EQ(square.rows, 8);
    EXPECT_EQ(ragged.columns, 8);
    EXPECT_EQ(ragged.rows, 7);
    EXPECT_EQ(fixed.columns, 4);
    EXPECT_EQ(fixed.rows, 3);
    EXPECT_EQ(clamped.columns, 3);
    EXPECT_EQ(clamped.rows, 1);
}

/// @brief Tile origin is row major from top left like sprite rect.
TEST_F(FlipbookMotionVectorEncodingTest, TileOriginIsRowMajorFromTopLeftLikeSpriteRect)
{
    const asset::FlipbookGrid grid = asset::ComputeFlipbookGrid(16, 4);

    const asset::FlipbookTileOrigin origin = asset::TileOriginPx(5, grid, 64, 32);

    // ParticlePass の SpriteRectForFrame: x = frame % columns, y = frame / columns。
    EXPECT_EQ(origin.x, 64u);
    EXPECT_EQ(origin.y, 32u);
}

/// @brief Dilation fills uncovered texels without crossing tiles.
TEST_F(FlipbookMotionVectorEncodingTest, DilationFillsUncoveredTexelsWithoutCrossingTiles)
{
    // 2x2 のタイル 2 枚を横に並べた 4x2 の Atlas。各タイルに 1 画素だけ覆われた画素がある。
    const asset::FlipbookGrid grid = asset::ComputeFlipbookGrid(2, 2);
    std::vector<math::Vector2> motion(8, math::Vector2::ZERO);
    std::vector<float> coverage(8, 0.0f);
    motion[0] = { 1.0f, 0.0f };
    coverage[0] = 1.0f;
    motion[7] = { 0.0f, 5.0f };
    coverage[7] = 1.0f;

    asset::DilateMotion(motion, coverage, 4, 2, grid, 2, 2, /*iterations=*/4);

    for (const int index : { 0, 1, 4, 5 })
        EXPECT_VEC2_NEAR(motion[index], (math::Vector2{ 1.0f, 0.0f }), testkit::kTolerance) << "index=" << index;
    for (const int index : { 2, 3, 6, 7 })
        EXPECT_VEC2_NEAR(motion[index], (math::Vector2{ 0.0f, 5.0f }), testkit::kTolerance) << "index=" << index;
}

/// @brief Color texel is sRGB encoded with linear alpha and reports clipping.
TEST_F(FlipbookMotionVectorEncodingTest, ColorTexelIsSrgbEncodedWithLinearAlphaAndReportsClipping)
{
    const asset::EncodedColorTexel inRange = asset::EncodeColorTexel({ 0.25f, 0.5f, 0.0f, 0.5f }, 2.0f);
    const asset::EncodedColorTexel clipped = asset::EncodeColorTexel({ 0.1f, 0.0f, 3.0f, 1.0f }, 1.0f);

    const auto expected = [](float linear) {
        return static_cast<int>(scene::ParticleLinearToSrgb(linear) * 255.0f + 0.5f);
    };
    EXPECT_EQ(inRange.r, expected(0.5f));
    EXPECT_EQ(inRange.g, expected(1.0f));
    EXPECT_EQ(inRange.b, 0);
    EXPECT_EQ(inRange.a, 128);
    EXPECT_FALSE(inRange.clipped);
    EXPECT_TRUE(clipped.clipped);
    EXPECT_EQ(clipped.b, 255);
}

} // namespace fbzz::tests
