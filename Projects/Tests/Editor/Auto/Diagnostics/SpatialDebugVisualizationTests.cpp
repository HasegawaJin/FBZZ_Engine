/// @file    SpatialDebugVisualizationTests.cpp
/// @brief   Spatial diagnostics opt-in, independent contents, and public operator argument contracts.
/// @author  Hasegawa Jin
/// @date    2026-10-24
#include <TestKit/TestKit.hpp>
#include <TestKit/Editor/EditorFixture.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Diagnostics/Rendering/SpatialDebugVisualization.hpp>
#include <Editor/Diagnostics/Rendering/SpatialDebugOverlay.hpp>
#include <Engine/Scene/Physics/SpatialDebugSnapshot.hpp>
#include <memory>
#include <Engine/Scene/Rendering/ScriptDebugDraw.hpp>

namespace fbzz::tests {

class SpatialDebugVisualizationTest : public testkit::EditorFixture {
protected:
    editor::OperatorRegistry m_registry;
    editor::UndoStack m_undo;

    void SetUp() override
    {
        EditorFixture::SetUp();
        editor::RegisterRenderOperators(m_registry);
        Context().operators = &m_registry;
        Context().undoStack = &m_undo;
    }

    editor::OpResult Configure(const editor::OpArgs& args)
    {
        return editor::InvokeOperator(Context(), "render.set_spatial_debug", args);
    }
};

/// @brief Defaults request no capture and disabled contents never request copies.
TEST_F(SpatialDebugVisualizationTest, DefaultsRequestNoCaptureAndDisabledContentsNeverRequestCopies)
{
    auto& settings = Context().spatialDebugVisualization.settings;
    EXPECT_FALSE(settings.AnyCapture());
    settings.proxyBounds = true;
    settings.candidatePairs = true;
    EXPECT_FALSE(settings.CapturesHierarchy());
    EXPECT_FALSE(settings.CapturesProxyBounds());
    EXPECT_FALSE(settings.CapturesCandidatePairs());
    EXPECT_FALSE(settings.AnyCapture());
    settings.enabled = true;
    EXPECT_TRUE(settings.CapturesHierarchy());
    EXPECT_TRUE(settings.CapturesProxyBounds());
    EXPECT_TRUE(settings.CapturesCandidatePairs());
    settings.hierarchy = false;
    settings.proxyBounds = false;
    settings.candidatePairs = false;
    EXPECT_FALSE(settings.AnyCapture());
}

/// @brief UI clamps depth order and hard draw budget.
TEST_F(SpatialDebugVisualizationTest, UiClampsDepthOrderAndHardDrawBudget)
{
    editor::SpatialDebugSettings settings;
    settings.minDepth = 100;
    settings.maxDepth = -2;
    settings.maxDrawCommands = 50000;
    settings.Clamp();
    EXPECT_EQ(settings.minDepth, 64);
    EXPECT_EQ(settings.maxDepth, 64);
    EXPECT_EQ(settings.maxDrawCommands, 4096);
    settings.minDepth = -5;
    settings.maxDepth = 5;
    settings.maxDrawCommands = 0;
    settings.Clamp();
    EXPECT_EQ(settings.minDepth, 0);
    EXPECT_EQ(settings.maxDepth, 5);
    EXPECT_EQ(settings.maxDrawCommands, 1);
}

/// @brief The public operator composes contents without touching the scene or the undo history.
TEST_F(SpatialDebugVisualizationTest, PublicOperatorComposesContentsWithoutSceneOrUndo)
{
    editor::OpArgs args;
    args.Set("enabled", true);
    args.Set("hierarchy", false);
    args.Set("proxy_bounds", true);
    args.Set("candidate_pairs", true);
    args.Set("selected_only", true);
    args.Set("min_depth", 1);
    args.Set("max_depth", 6);
    args.Set("max_draw_commands", 40);
    ASSERT_TRUE(Configure(args).ok);
    const auto& settings = Context().spatialDebugVisualization.settings;
    EXPECT_FALSE(settings.CapturesHierarchy());
    EXPECT_TRUE(settings.CapturesProxyBounds());
    EXPECT_TRUE(settings.CapturesCandidatePairs());
    EXPECT_TRUE(settings.selectedOnly);
    EXPECT_EQ(settings.minDepth, 1);
    EXPECT_EQ(settings.maxDepth, 6);
    EXPECT_EQ(settings.maxDrawCommands, 40);
    EXPECT_EQ(Context().activeScene, nullptr);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

/// @brief Invalid arguments leave all settings untouched.
TEST_F(SpatialDebugVisualizationTest, InvalidArgumentsLeaveAllSettingsUntouched)
{
    const auto& settings = Context().spatialDebugVisualization.settings;
    editor::OpArgs reversed;
    reversed.Set("enabled", true);
    reversed.Set("min_depth", 12);
    reversed.Set("max_depth", 4);
    EXPECT_FALSE(Configure(reversed).ok);
    EXPECT_FALSE(settings.enabled);
    EXPECT_EQ(settings.minDepth, 0);
    editor::OpArgs overBudget;
    overBudget.Set("enabled", true);
    overBudget.Set("max_draw_commands", 4097);
    EXPECT_FALSE(Configure(overBudget).ok);
    EXPECT_FALSE(settings.enabled);
    EXPECT_EQ(settings.maxDrawCommands, 512);
}

/// @brief The debug menu toggle keeps the chosen contents while disabled.
TEST_F(SpatialDebugVisualizationTest, DebugMenuTogglePreservesDisabledContents)
{
    editor::OpArgs on;
    on.Set("enabled", true);
    ASSERT_TRUE(editor::InvokeOperator(Context(), "render.show_physics_broadphase", on).ok);
    auto& settings = Context().spatialDebugVisualization.settings;
    EXPECT_TRUE(settings.CapturesHierarchy());
    settings.proxyBounds = true;
    settings.candidatePairs = true;
    editor::OpArgs off;
    off.Set("enabled", false);
    ASSERT_TRUE(editor::InvokeOperator(Context(), "render.show_physics_broadphase", off).ok);
    EXPECT_FALSE(settings.AnyCapture());
    EXPECT_TRUE(settings.proxyBounds);
    EXPECT_TRUE(settings.candidatePairs);
}

/// @brief Status query reports settings and actual counts without mutation.
TEST_F(SpatialDebugVisualizationTest, StatusQueryReportsSettingsAndActualCountsWithoutMutation)
{
    auto& state = Context().spatialDebugVisualization;
    state.status = "Waiting for a completed Physics step";
    state.drawCommands = 9;
    const auto* op = m_registry.Find("render.get_spatial_debug");
    ASSERT_NE(op, nullptr);
    EXPECT_EQ(op->kind, editor::OpKind::Query);
    const auto result = editor::InvokeOperator(Context(), "render.get_spatial_debug");
    ASSERT_TRUE(result.ok);
    ASSERT_NE(result.data.Find("status"), nullptr);
    EXPECT_EQ(result.data.Find("status")->AsString(), state.status);
    ASSERT_NE(result.data.Find("draw_commands"), nullptr);
    EXPECT_EQ(result.data.Find("draw_commands")->AsInt(), 9);
    EXPECT_FALSE(state.settings.enabled);
    EXPECT_EQ(state.drawCommands, 9u);
    EXPECT_EQ(m_undo.GetHistorySize(), 0u);
}

namespace {
editor::SpatialDebugOverlayContext OverlayContext()
{
    return {.sceneGeneration = 17, .expectedRevision = 8};
}
} /// @note namespace

/// @brief Physics builder combines contents within one budget and checks request lifetime.
TEST_F(SpatialDebugVisualizationTest, PhysicsBuilderCombinesContentsWithinOneBudgetAndChecksRequestLifetime)
{
    auto broadphase = std::make_shared<physics::BroadPhaseDebugSnapshot>();
    broadphase->worldEpoch = 2;
    broadphase->sequence = 3;
    broadphase->structure = physics::BroadPhaseDebugStructure::BVH;
    broadphase->request.enabled = true;
    broadphase->candidatePairsAvailable = true;
    physics::BroadPhaseDebugNode node;
    node.bounds = {{0, 0, 0}, {2, 2, 2}};
    broadphase->nodes.push_back(node);
    physics::BroadPhaseDebugProxy proxy;
    proxy.bounds = node.bounds;
    broadphase->proxies.push_back(proxy);
    physics::BroadPhaseDebugPair pair;
    pair.boundsA = node.bounds;
    pair.boundsB = {{2, 2, 2}, {4, 4, 4}};
    broadphase->pairs.push_back(pair);
    scene::PhysicsSpatialDebugSnapshot snapshot;
    snapshot.sceneGeneration = 17;
    snapshot.revision = 8;
    snapshot.physics = broadphase;
    editor::SpatialDebugSettings settings;
    settings.enabled = true;
    settings.proxyBounds = true;
    settings.candidatePairs = true;
    settings.maxDrawCommands = 2;
    std::vector<scene::ScriptDebugDrawCommand> commands;
    auto result = editor::BuildPhysicsSpatialDebugCommands(snapshot, settings, OverlayContext(), commands);
    EXPECT_TRUE(result.snapshotAccepted);
    EXPECT_EQ(commands.size(), 2u);
    EXPECT_NE(result.status.find("DRAW BUDGET TRUNCATED"), std::string::npos);
    commands.clear();
    settings.hierarchy = false;
    settings.proxyBounds = false;
    result = editor::BuildPhysicsSpatialDebugCommands(snapshot, settings, OverlayContext(), commands);
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_EQ(commands.front().type, scene::ScriptDebugDrawType::Line);
    EXPECT_VEC3_NEAR(commands.front().a, (math::Vector3{1, 1, 1}), 1e-6f);
    EXPECT_VEC3_NEAR(commands.front().b, (math::Vector3{3, 3, 3}), 1e-6f);
    commands.clear();
    snapshot.revision = 7;
    EXPECT_FALSE(editor::BuildPhysicsSpatialDebugCommands(snapshot, settings, OverlayContext(), commands).snapshotAccepted);
    EXPECT_TRUE(commands.empty());
    snapshot.revision = 8;
    broadphase->candidatePairsAvailable = false;
    result = editor::BuildPhysicsSpatialDebugCommands(snapshot, settings, OverlayContext(), commands);
    EXPECT_TRUE(commands.empty());
    EXPECT_NE(result.status.find("pairs unavailable"), std::string::npos);
    settings.selectedOnly = true;
    broadphase->selectionValid = false;
    broadphase->workLimitReached = true;
    result = editor::BuildPhysicsSpatialDebugCommands(snapshot, settings, OverlayContext(), commands);
    EXPECT_TRUE(commands.empty());
    EXPECT_NE(result.status.find("lookup budget reached"), std::string::npos);
}

} /// @note namespace fbzz::tests
