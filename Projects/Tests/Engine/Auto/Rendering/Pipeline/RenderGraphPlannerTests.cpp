/// @file    RenderGraphPlannerTests.cpp
/// @brief   RenderGraphPlanner (計画だけ) を RenderGraph の窓口なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 宣言を直接組み、Plan・Validate・Describe の結果を見る。パスは実行しない (本体が呼ばれないことも確かめる)。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraphDeclaration.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using renderer::RenderGraphDeclaration;
using renderer::RenderGraphExecutionReport;
using renderer::RenderGraphPlanner;
using renderer::RenderGraphResourceDesc;
using renderer::RenderGraphResourceKind;
using renderer::RenderGraphScheduleMode;

RenderGraphResourceDesc TransientRT()
{
    return RenderGraphResourceDesc{ RenderGraphResourceKind::RenderTarget, 64, 64,
                                    renderer::Format::RGBA16F, 1, true, false, true };
}

std::vector<std::string> NamesOf(const RenderGraphDeclaration& declaration, const std::vector<size_t>& indices)
{
    std::vector<std::string> names;
    for (const size_t index : indices) {
        names.push_back(declaration.Passes()[index].name);
    }
    return names;
}

} // namespace

class RenderGraphPlannerTest : public testkit::Fixture {};

/// @brief 生産者を後ろに登録しても、依存に従って並べる。パス本体は呼ばない。
TEST_F(RenderGraphPlannerTest, OrdersByDependencyWithoutRunningPasses)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("Consumer", { "HDR" }, { "Out" }, [] { ADD_FAILURE(); });
    declaration.AddPass("Producer", {}, { "HDR" }, [] { ADD_FAILURE(); });
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    EXPECT_EQ(NamesOf(declaration, report.executionOrder), (std::vector<std::string>{ "Producer", "Consumer" }));
    EXPECT_TRUE(report.culledPasses.empty());
    EXPECT_TRUE(report.profiles.empty());
}

/// @brief 出力へ流れ込まないパスは除外され、allowCulling=false は残る。
TEST_F(RenderGraphPlannerTest, CullsDeadPassesUnlessCullingIsDisallowed)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("Live", {}, { "Out" }, [] {});
    declaration.AddPass("Dead", {}, { "Unused" }, [] {});
    declaration.AddPass("Pinned", {}, { "Unused2" }, [] {}, false);
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    EXPECT_EQ(NamesOf(declaration, report.culledPasses), (std::vector<std::string>{ "Dead" }));
    EXPECT_EQ(NamesOf(declaration, report.executionOrder), (std::vector<std::string>{ "Live", "Pinned" }));
}

/// @brief 出力の書き手が居ないと失敗し、デバッグフックへ理由が届く。
TEST_F(RenderGraphPlannerTest, MissingOutputWriterFailsAndReportsThroughDebugHook)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", {}, { "X" }, [] {});
    declaration.SetOutputs({ "Missing" });

    std::vector<std::string> messages;
    RenderGraphPlanner planner;
    planner.SetDebugLogHook([&](const char* message) { messages.emplace_back(message); });
    RenderGraphExecutionReport report;

    EXPECT_FALSE(planner.Plan(declaration, report));
    EXPECT_FALSE(planner.Validate(declaration));
    ASSERT_FALSE(messages.empty());
    EXPECT_NE(messages[0].find("Missing"), std::string::npos);
}

/// @brief 生産者の居ない読みは、生きているパスのぶんだけ失敗にする。imported なら通る。
TEST_F(RenderGraphPlannerTest, UnresolvedReadFailsOnlyForLivePassesAndImportedResourcesPass)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", { "Ghost" }, { "Out" }, [] {});
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    EXPECT_FALSE(planner.Plan(declaration, report));

    RenderGraphResourceDesc imported = TransientRT();
    imported.external = true;
    declaration.DeclareResource("Ghost", imported);
    EXPECT_TRUE(planner.Plan(declaration, report));
}

/// @brief 依存が循環すると失敗する。
TEST_F(RenderGraphPlannerTest, DependencyCycleFails)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("A", { "B" }, { "A" }, [] {});
    declaration.AddPass("B", { "A" }, { "B" }, [] {});
    declaration.SetOutputs({ "A" });

    RenderGraphPlanner planner;
    EXPECT_FALSE(planner.Validate(declaration));
}

/// @brief 寿命が重ならない同型の一時資源は同じ alias group になる。
TEST_F(RenderGraphPlannerTest, AliasesTransientResourcesWithDisjointLifetimes)
{
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("T0", TransientRT());
    declaration.DeclareResource("T1", TransientRT());
    declaration.AddPass("P0", {}, { "T0" }, [] {});
    declaration.AddPass("P1", { "T0" }, { "Mid" }, [] {});
    declaration.AddPass("P2", { "Mid" }, { "T1" }, [] {});
    declaration.AddPass("P3", { "T1" }, { "Out" }, [] {});
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    int groupT0 = -2;
    int groupT1 = -3;
    for (const auto& lifetime : report.lifetimes) {
        if (lifetime.name == "T0") {
            groupT0 = lifetime.aliasGroup;
        }
        if (lifetime.name == "T1") {
            groupT1 = lifetime.aliasGroup;
        }
    }
    EXPECT_GE(groupT0, 0);
    EXPECT_EQ(groupT0, groupT1);
}

/// @brief ブラックボードのキーは依存の順序には載るが、資源寿命には載らない。
TEST_F(RenderGraphPlannerTest, BlackboardNamesOrderPassesButHaveNoLifetime)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("Reader", { "bb:key" }, { "Out" }, [] {});
    declaration.AddPass("Writer", {}, { "bb:key" }, [] {});
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    EXPECT_EQ(NamesOf(declaration, report.executionOrder), (std::vector<std::string>{ "Writer", "Reader" }));
    for (const auto& lifetime : report.lifetimes) {
        EXPECT_NE(lifetime.name, "bb:key");
    }
}

/// @brief 方針の既定は登録順で、設定は保持される。Describe の先頭行に出る。
TEST_F(RenderGraphPlannerTest, DescribeStartsWithPolicyAndListsPassesInExecutionOrder)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("First", {}, { "Out" }, [] {});
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    EXPECT_EQ(planner.GetScheduleMode(), RenderGraphScheduleMode::RegistrationOrder);
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    const std::string text = planner.Describe(declaration, report);
    EXPECT_EQ(text.rfind("policy RegistrationOrder\npass 0 First\n", 0), 0u);

    planner.SetScheduleMode(RenderGraphScheduleMode::MinimizeLifetimes);
    EXPECT_EQ(planner.Describe(declaration, report).rfind("policy MinimizeLifetimes\n", 0), 0u);
}

/// @brief 範囲外のパス番号は `<invalid>` と表示する。
TEST_F(RenderGraphPlannerTest, DescribeMarksOutOfRangePassIndexAsInvalid)
{
    RenderGraphDeclaration declaration;
    RenderGraphExecutionReport report;
    report.executionOrder = { 5 };

    RenderGraphPlanner planner;
    EXPECT_NE(planner.Describe(declaration, report).find("pass 0 <invalid>"), std::string::npos);
}

/// @brief 表示名の対応。
TEST_F(RenderGraphPlannerTest, DescribeNamesFormatsAndKinds)
{
    EXPECT_STREQ(RenderGraphPlanner::DescribeFormat(renderer::Format::RGBA16F), "RGBA16F");
    EXPECT_STREQ(RenderGraphPlanner::DescribeFormat(renderer::Format::R8), "R8");
    EXPECT_STREQ(RenderGraphPlanner::DescribeKind(RenderGraphResourceKind::Buffer), "Buffer");
    EXPECT_STREQ(RenderGraphPlanner::DescribeKind(RenderGraphResourceKind::Unknown), "Unknown");
}

} // namespace fbzz::tests
