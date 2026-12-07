/// @file    TerrainChunkSelectionTests.cpp
/// @brief   地形チャンクのカリング境界・LOD 選択・高さ場の証明に使う、GPU を使わない形状判定を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Features/Geometry/Surfaces/TerrainChunkCulling.hpp"
#include "../../../../Graphics/src/Features/Geometry/Surfaces/TerrainLodSelection.hpp"
#include "../../../../Graphics/src/Features/Geometry/Surfaces/TerrainOcclusionProofMath.hpp"
#include <Graphics/Frame/RenderData/Effects/RenderTerrainInput.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace fbzz::tests {
namespace {

namespace r = fbzz::renderer;

class TerrainChunkSelectionTest : public testkit::Fixture {};

/// @brief LOD 選択の入力 (地形とパッチ) を原点中心・チャンク幅 10 m で作る。
struct LodScene {
    r::RenderTerrainInput input; ///< 距離だけで LOD が決まる地形。
    r::RenderTerrainPatch patch; ///< 原点を中心とする 2 m 四方のパッチ。
};

LodScene MakeLodScene(float farLodDistance)
{
    LodScene scene;
    scene.input.chunkWorldSize = 10.0f;
    scene.input.farLodDistance = farLodDistance;
    scene.input.constants.worldMatrix = math::Matrix4::Identity();
    scene.patch.aabbMin = {-1.0f, 0.0f, -1.0f};
    scene.patch.aabbMax = {1.0f, 0.0f, 1.0f};
    scene.patch.indexCountLOD = {600, 300, 150, 60};
    scene.patch.indexBufferLOD[r::TERRAIN_FAR_LOD_INDEX].id = 1;
    return scene;
}

/// @brief 平行移動・拡大を含む行列でも、ワールド AABB が変換後の 8 隅を包む。
TEST_F(TerrainChunkSelectionTest, CullBoundsEncloseTransformedCorners)
{
    const auto world = math::Matrix4::Translate({10.0f, 0.0f, -4.0f}) * math::Matrix4::Scale({2.0f, 3.0f, 1.0f});
    const auto bounds = r::ComputeTerrainChunkCullBounds(world, {-1.0f, 0.0f, -1.0f}, {1.0f, 2.0f, 3.0f});
    EXPECT_FLOAT_EQ(bounds.center.x, 10.0f);
    EXPECT_FLOAT_EQ(bounds.center.y, 3.0f);
    EXPECT_FLOAT_EQ(bounds.center.z, -3.0f);
    EXPECT_FLOAT_EQ(bounds.halfExtents.x, 2.0f);
    EXPECT_FLOAT_EQ(bounds.halfExtents.y, 3.0f);
    EXPECT_FLOAT_EQ(bounds.halfExtents.z, 2.0f);
}

/// @brief 視錐台の前にあるチャンクは見え、背後と遠い側方にあるチャンクは落ちる。
TEST_F(TerrainChunkSelectionTest, ChunkVisibilityFollowsFrustum)
{
    const auto view = math::Matrix4::LookAt({0.0f, 0.0f, -10.0f}, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
    const auto projection = math::Matrix4::Perspective(1.0f, 1.0f, 0.1f, 100.0f);
    const auto frustum = math::Frustum::FromViewProjection(projection * view);
    const auto identity = math::Matrix4::Identity();
    const math::Vector3 low{-1.0f, -1.0f, -1.0f};
    const math::Vector3 high{1.0f, 1.0f, 1.0f};
    EXPECT_TRUE(r::IsTerrainChunkVisible(frustum, identity, low, high));
    EXPECT_FALSE(r::IsTerrainChunkVisible(frustum, math::Matrix4::Translate({0.0f, 0.0f, -50.0f}), low, high));
    EXPECT_FALSE(r::IsTerrainChunkVisible(frustum, math::Matrix4::Translate({1000.0f, 0.0f, 0.0f}), low, high));
}

/// @brief 距離の 2 乗がチャンク幅の 2 倍・6 倍を境に、LOD 0・1・2 へ切り替わる。
TEST_F(TerrainChunkSelectionTest, LodBandsFollowChunkWorldSize)
{
    const auto scene = MakeLodScene(0.0f);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {10.0f, 0.0f, 0.0f}), 0);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {19.9f, 0.0f, 0.0f}), 0);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {30.0f, 0.0f, 0.0f}), 1);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {100.0f, 0.0f, 0.0f}), 2);
}

/// @brief 最遠 LOD は距離が閾値以上で、三角形が減る場合だけ選ばれる。
TEST_F(TerrainChunkSelectionTest, FarLodRequiresDistanceAndFewerTriangles)
{
    auto scene = MakeLodScene(200.0f);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {100.0f, 0.0f, 0.0f}), 2);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {250.0f, 0.0f, 0.0f}),
        static_cast<int>(r::TERRAIN_FAR_LOD_INDEX));
    // 穴を含む格子で三角形が減らないときは、遠くても粗い LOD へ切り替えない。
    scene.patch.indexCountLOD[r::TERRAIN_FAR_LOD_INDEX] = scene.patch.indexCountLOD[r::TERRAIN_FAR_LOD_INDEX - 1];
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {250.0f, 0.0f, 0.0f}), 2);
}

/// @brief ファイバー表面は、距離 LOD を切ると常に LOD 0、入れると遠方の閾値で LOD を落とせる。
TEST_F(TerrainChunkSelectionTest, FiberSurfacePreservesDetailNearCamera)
{
    auto scene = MakeLodScene(0.0f);
    scene.input.fiberSurface = true;
    scene.input.fiberDistanceLod = false;
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {100.0f, 0.0f, 0.0f}), 0);
    scene.input.fiberDistanceLod = true;
    scene.input.fiberLodFar = 40.0f;
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {30.0f, 0.0f, 0.0f}), 0);
    EXPECT_EQ(r::terrain_lod_detail::SelectTerrainLOD(scene.input, scene.patch, {100.0f, 0.0f, 0.0f}), 2);
}

/// @brief 頂点 columns x rows の格子を、1 セル 2 枚の正向きの三角形で覆う索引を作る。
std::vector<uint16_t> MakeGridIndices(uint32_t columns, uint32_t rows)
{
    std::vector<uint16_t> indices;
    for (uint32_t z = 0; z + 1 < rows; ++z) {
        for (uint32_t x = 0; x + 1 < columns; ++x) {
            const auto a = static_cast<uint16_t>(z * columns + x);
            const auto b = static_cast<uint16_t>(a + columns);
            const auto c = static_cast<uint16_t>(a + 1);
            const auto d = static_cast<uint16_t>(b + 1);
            indices.insert(indices.end(), {a, b, c, c, b, d});
        }
    }
    return indices;
}

/// @brief 格子を一重に覆う索引は証明でき、穴・反転・範囲外の頂点は証明できない。
TEST_F(TerrainChunkSelectionTest, FullTopologyAcceptsOnlySingleCoverOfTheGrid)
{
    r::TerrainOcclusionGeometry geometry;
    geometry.heights.assign(9, 0.0f);
    r::TerrainGpuPatch grid;
    grid.columns = 3;
    grid.rows = 3;
    const auto indices = MakeGridIndices(3, 3);
    ASSERT_EQ(indices.size(), 24u);
    EXPECT_TRUE(r::HasFullTerrainTopology(geometry, grid, indices));

    auto hole = indices;
    hole.resize(hole.size() - 3);
    EXPECT_FALSE(r::HasFullTerrainTopology(geometry, grid, hole));

    auto flipped = indices;
    std::swap(flipped[1], flipped[2]);
    EXPECT_FALSE(r::HasFullTerrainTopology(geometry, grid, flipped));

    auto outOfRange = indices;
    outOfRange[0] = 9;
    EXPECT_FALSE(r::HasFullTerrainTopology(geometry, grid, outOfRange));

    auto duplicated = indices;
    std::copy(indices.begin(), indices.begin() + 3, duplicated.begin() + 3);
    EXPECT_FALSE(r::HasFullTerrainTopology(geometry, grid, duplicated));
}

/// @brief 辺だけを共有するタイルは重ならず、面積が重なるタイルは重なりとみなす。
TEST_F(TerrainChunkSelectionTest, TilesDisjointAllowsSharedEdgesOnly)
{
    const std::array<r::TerrainVolume, 2> adjacent{{{{0, 0, 0}, {10, 0, 10}}, {{10, 0, 0}, {20, 0, 10}}}};
    EXPECT_TRUE(r::TerrainTilesDisjoint(adjacent));
    const std::array<r::TerrainVolume, 2> overlapping{{{{0, 0, 0}, {10, 0, 10}}, {{5, 0, 5}, {15, 0, 15}}}};
    EXPECT_FALSE(r::TerrainTilesDisjoint(overlapping));
    const std::array<r::TerrainVolume, 3> diagonal{{{{0, 0, 0}, {10, 0, 10}}, {{10, 0, 10}, {20, 0, 20}}, {{0, 0, 10}, {10, 0, 20}}}};
    EXPECT_TRUE(r::TerrainTilesDisjoint(diagonal));
}

/// @brief 列が箱の XZ 矩形を隙間なく覆うときだけ、覆っているとみなす。
TEST_F(TerrainChunkSelectionTest, ColumnsCoverFootprintRequiresNoGap)
{
    const r::TerrainVolume bounds{{0, 0, 0}, {10, 5, 10}};
    const std::array<r::TerrainVolume, 2> halves{{{{0, 0, 0}, {5, 5, 10}}, {{5, 0, 0}, {10, 5, 10}}}};
    EXPECT_TRUE(r::TerrainColumnsCoverFootprint(halves, bounds));
    const std::array<r::TerrainVolume, 2> gap{{{{0, 0, 0}, {4, 5, 10}}, {{5, 0, 0}, {10, 5, 10}}}};
    EXPECT_FALSE(r::TerrainColumnsCoverFootprint(gap, bounds));
    EXPECT_FALSE(r::TerrainColumnsCoverFootprint(std::span<const r::TerrainVolume>{}, bounds));
}

} // namespace
} // namespace fbzz::tests
