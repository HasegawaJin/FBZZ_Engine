/// @file    RenderGraphBundleTests.cpp
/// @brief   RenderGraph が 4 つのクラス (宣言・計画・実行・ブラックボード) を束ねる境界 (Clear の範囲・ブラックボードの持ち主・Plan 済みの保証) を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>

namespace fbzz::tests {
namespace {

using RG = renderer::RenderGraph;

inline constexpr renderer::BlackboardKey<int> FACADE_VALUE{ "facadeValue" };

} // namespace

class RenderGraphBundleTest : public testkit::Fixture {};

/// @brief Clear は宣言と計画結果を捨てるが、ブラックボードと方針は残す。
TEST_F(RenderGraphBundleTest, ClearDropsDeclarationAndReportButKeepsBlackboardAndPolicy)
{
    RG graph;
    graph.Planner().SetScheduleMode(renderer::RenderGraphScheduleMode::MinimizeLifetimes);
    graph.Blackboard().Set(FACADE_VALUE, 7);
    graph.Declaration().AddPass("A", {}, { "Out" }, [] {});
    graph.Declaration().SetOutputs({ "Out" });
    ASSERT_TRUE(graph.Plan());
    ASSERT_FALSE(graph.GetLastReport().executionOrder.empty());

    graph.Clear();

    EXPECT_TRUE(graph.Declaration().Passes().empty());
    EXPECT_TRUE(graph.GetLastReport().executionOrder.empty());
    EXPECT_EQ(graph.Blackboard().Value(FACADE_VALUE), 7);
    EXPECT_EQ(graph.Planner().GetScheduleMode(), renderer::RenderGraphScheduleMode::MinimizeLifetimes);
    EXPECT_EQ(graph.Planner().GetScheduleMode(), renderer::RenderGraphScheduleMode::MinimizeLifetimes);
}

/// @brief RenderGraph の Plan と Describe は、計画クラス単独の結果と一致する。
TEST_F(RenderGraphBundleTest, PlanAndDescribeMatchThePlannerResult)
{
    RG graph;
    graph.Declaration().AddPass("Consumer", { "HDR" }, { "Out" }, [] {});
    graph.Declaration().AddPass("Producer", {}, { "HDR" }, [] {});
    graph.Declaration().SetOutputs({ "Out" });
    ASSERT_TRUE(graph.Plan());

    renderer::RenderGraphExecutionReport direct;
    ASSERT_TRUE(graph.Planner().Plan(graph.Declaration(), direct));
    EXPECT_EQ(graph.GetLastReport().executionOrder, direct.executionOrder);
    EXPECT_EQ(graph.DescribeLastPlan(), graph.Planner().Describe(graph.Declaration(), direct));
}

/// @brief Plan 済みでなくても Execute は計画してから呼ぶ。失敗した計画では呼ばない。
TEST_F(RenderGraphBundleTest, ExecutePlansFirstAndSkipsPassesWhenPlanFails)
{
    RG ok;
    int ran = 0;
    ok.Declaration().AddPass("A", {}, { "Out" }, [&] { ++ran; });
    ok.Declaration().SetOutputs({ "Out" });
    EXPECT_TRUE(ok.Execute());
    EXPECT_EQ(ran, 1);

    RG broken;
    broken.Declaration().AddPass("A", {}, { "X" }, [&] { ++ran; });
    broken.Declaration().SetOutputs({ "Missing" });
    EXPECT_FALSE(broken.Execute());
    EXPECT_EQ(ran, 1);
}

} // namespace fbzz::tests
