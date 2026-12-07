/// @file    RenderMeshBvhDebugCaptureTests.cpp
/// @brief   BVH 診断の取り出しが、実際の木・深さ範囲・選択経路・線形方式を正しく写すことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include "../../../../Graphics/src/Renderer/Visibility/RenderMeshBvhDebugCapture.hpp"
#include "../../../../Graphics/src/Renderer/Visibility/RenderMeshSpatialIndex.hpp"
#include <cstdint>
#include <vector>

namespace fbzz::tests {
namespace {
using namespace renderer::spatial_detail;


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

class RenderMeshBvhDebugCaptureTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        testkit::Fixture::SetUp();
        options.mode = QueryMode::BVH;
        options.minimumTreeItems = 1;
        request.enabled = true;
        request.sceneGeneration = 7;
    }
    IndexOptions options;
    renderer::RenderBvhDebugRequest request;
};
} /// @note namespace

/// @brief A linear request reports LINEAR_MODE and copies no nodes.
TEST_F(RenderMeshBvhDebugCaptureTest, LinearModeReportsAvailabilityWithoutNodes)
{
    RenderMeshSpatialIndex index;
    (void)index.Refresh(7, Sources(64), options);
    renderer::RenderBvhDebugSnapshot capture;
    RenderMeshBvhDebugCapture(index).Capture(request, capture, QueryMode::LINEAR);
    EXPECT_EQ(capture.availability, renderer::RenderBvhDebugAvailability::LINEAR_MODE);
    EXPECT_TRUE(capture.nodes.empty());
}

/// @brief An index without a current tree reports NO_CURRENT_TREE.
TEST_F(RenderMeshBvhDebugCaptureTest, IndexWithoutTreeReportsNoCurrentTree)
{
    options.mode = QueryMode::LINEAR;
    RenderMeshSpatialIndex index;
    (void)index.Refresh(7, Sources(64), options);
    renderer::RenderBvhDebugSnapshot capture;
    RenderMeshBvhDebugCapture(index).Capture(request, capture, QueryMode::BVH);
    EXPECT_EQ(capture.availability, renderer::RenderBvhDebugAvailability::NO_CURRENT_TREE);
}

/// @brief Depth zero copies only the roots of the actual partitions.
TEST_F(RenderMeshBvhDebugCaptureTest, DepthRangeCopiesOnlyRequestedLevels)
{
    RenderMeshSpatialIndex index;
    const auto update = index.Refresh(7, Sources(128), options);
    request.maxDepth = 0;
    renderer::RenderBvhDebugSnapshot capture;
    RenderMeshBvhDebugCapture(index).Capture(request, capture, QueryMode::BVH);
    EXPECT_EQ(capture.availability, renderer::RenderBvhDebugAvailability::READY);
    EXPECT_EQ(capture.totalNodes, update.nodes);
    EXPECT_EQ(capture.nodes.size(), 2u);
    for (const auto& node : capture.nodes) {
        EXPECT_EQ(node.depth, 0u);
    }
}

/// @brief A selected source keeps its generation and a path to its leaf.
TEST_F(RenderMeshBvhDebugCaptureTest, SelectedSourcePathEndsAtItsLeaf)
{
    RenderMeshSpatialIndex index;
    (void)index.Refresh(7, Sources(128), options);
    request.selectedOnly = true;
    request.sourceIndex = 5;
    request.sourceGeneration = 3;
    renderer::RenderBvhDebugSnapshot capture;
    RenderMeshBvhDebugCapture(index).Capture(request, capture, QueryMode::BVH);
    EXPECT_TRUE(capture.selectedFound);
    ASSERT_FALSE(capture.nodes.empty());
    bool foundLeaf = false;
    for (const auto& node : capture.nodes) {
        EXPECT_TRUE(node.selectedPath);
        if (node.leaf) {
            foundLeaf = true;
            EXPECT_EQ(node.sourceIndex, 5u);
            EXPECT_EQ(node.sourceGeneration, 3u);
        }
    }
    EXPECT_TRUE(foundLeaf);
}

} /// @note namespace fbzz::tests
