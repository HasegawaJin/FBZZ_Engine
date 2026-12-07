/// @file    RenderMeshFrustumQueryTests.cpp
/// @brief   視錐台の和集合の問い合わせが、索引を変えずに線形走査と同じ序数列を返すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Renderer/Visibility/RenderMeshFrustumQuery.hpp"
#include "../../../../Graphics/src/Renderer/Visibility/RenderMeshSpatialIndex.hpp"
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace fbzz::tests {
namespace {
using namespace renderer::spatial_detail;

math::Frustum View(const math::Vector3& position, const math::Vector3& forward = {0, 0, 1})
{
    return math::Frustum::FromViewProjection(math::Matrix4::Perspective(math::ToRad(70.0f), 1.2f, 0.1f, 200.0f)
        * math::Matrix4::LookAt(position, position + forward, math::Vector3::UP));
}

std::vector<MeshSource> Sources(size_t count)
{
    std::vector<MeshSource> sources;
    sources.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        MeshSource source;
        source.identity = {static_cast<uint32_t>(index), 3, index + 1, false};
        source.center = {static_cast<float>(static_cast<int>(index % 32) - 16) * 8.0f,
            static_cast<float>(static_cast<int>(index / 32 % 8) - 4) * 7.0f,
            10.0f + static_cast<float>(index / 256) * 30.0f};
        source.radius = 1.0f;
        source.dynamic = index % 7 == 0;
        sources.push_back(source);
    }
    return sources;
}

class RenderMeshFrustumQueryTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        options.mode = QueryMode::BVH;
        options.minimumTreeItems = 1;
    }
    IndexOptions options;
};
} /// @note namespace

/// @brief BVH and linear modes return the same sorted unique ordinals.
TEST_F(RenderMeshFrustumQueryTest, BvhAndLinearModesReturnTheSameSortedOrdinals)
{
    RenderMeshSpatialIndex index;
    (void)index.Refresh(1, Sources(200), options);
    const auto near = View({0, 0, 0}), side = View({60, 0, 0}, {-1, 0, 1});
    const std::array<const math::Frustum*, 2> views{&near, &side};
    const RenderMeshFrustumQuery query(index);
    QueryDiagnostics linearStats, treeStats;
    std::vector<uint32_t> linear, tree;
    query.QueryUnion(views, linear, linearStats, QueryMode::LINEAR);
    query.QueryUnion(views, tree, treeStats, QueryMode::BVH);
    EXPECT_FALSE(tree.empty());
    EXPECT_EQ(tree, linear);
    EXPECT_TRUE(std::is_sorted(tree.begin(), tree.end()));
    EXPECT_TRUE(linearStats.linear);
    EXPECT_FALSE(treeStats.linear);
}

/// @brief An empty volume span returns nothing and a null volume returns every source.
TEST_F(RenderMeshFrustumQueryTest, EmptyVolumesReturnNothingAndNullVolumeReturnsEverySource)
{
    RenderMeshSpatialIndex index;
    const auto sources = Sources(40);
    (void)index.Refresh(2, sources, options);
    const RenderMeshFrustumQuery query(index);
    QueryDiagnostics stats;
    std::vector<uint32_t> output;
    query.QueryUnion({}, output, stats);
    EXPECT_TRUE(output.empty());
    const std::array<const math::Frustum*, 1> unbounded{nullptr};
    query.QueryUnion(unbounded, output, stats);
    EXPECT_EQ(output.size(), sources.size());
    EXPECT_FALSE(stats.numericFallback);
}

/// @brief An index without a current tree answers by linear scan.
TEST_F(RenderMeshFrustumQueryTest, LinearModeIndexAnswersWithoutATree)
{
    options.mode = QueryMode::LINEAR;
    RenderMeshSpatialIndex index;
    (void)index.Refresh(3, Sources(64), options);
    const auto view = View({0, 0, 0});
    const std::array<const math::Frustum*, 1> views{&view};
    QueryDiagnostics stats;
    std::vector<uint32_t> output;
    RenderMeshFrustumQuery(index).QueryUnion(views, output, stats, QueryMode::BVH);
    EXPECT_TRUE(stats.linear);
    EXPECT_EQ(stats.testedLeaves, 64u);
}

/// @brief Querying never changes the retained index state.
TEST_F(RenderMeshFrustumQueryTest, QueryLeavesTheIndexUnchanged)
{
    RenderMeshSpatialIndex index;
    (void)index.Refresh(4, Sources(128), options);
    const size_t bytes = index.RetainedBytes();
    const size_t nodes = index.Population().nodes;
    const auto view = View({0, 0, 0});
    const std::array<const math::Frustum*, 1> views{&view};
    QueryDiagnostics stats;
    std::vector<uint32_t> output;
    RenderMeshFrustumQuery(index).QueryUnion(views, output, stats);
    EXPECT_EQ(index.RetainedBytes(), bytes);
    EXPECT_EQ(index.Population().nodes, nodes);
    EXPECT_TRUE(index.IsCurrent());
}

} /// @note namespace fbzz::tests
