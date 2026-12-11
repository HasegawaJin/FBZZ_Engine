/// @file    RenderGraphPlannerTests.cpp
/// @brief   RenderGraphPlanner (計画だけ) を RenderGraph の窓口なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note 宣言を直接組み、Plan・Validate・Describe の結果を見る。パスは実行しない (本体が呼ばれないことも確かめる)。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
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
using renderer::RenderResourceAccess;
using renderer::RenderResourceAccessPurpose;
using renderer::RenderResourceUsage;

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

/// @brief ポストプロセスのチェーン (ViewPipeline の AddPostProcessPasses と同じ登録順・同じ資源の読み書き) を宣言する。
/// @param[in] declaration 登録先。
/// @param[in] withBlackboard true なら、チェーンの結果・粒子の反応マスクを渡すブラックボードキーの申告を足す。
void DeclarePostProcessChain(RenderGraphDeclaration& declaration, bool withBlackboard)
{
    const auto bb = [withBlackboard](std::string_view keyName, RenderResourceUsage usage,
                                      RenderResourceAccessPurpose purpose = RenderResourceAccessPurpose::UNSPECIFIED) {
        std::vector<RenderResourceAccess> accesses;
        if (withBlackboard) {
            accesses.push_back({ renderer::BlackboardResourceName(keyName), usage, purpose });
        }
        return accesses;
    };
    const auto pass = [&](std::string_view name, std::vector<RenderResourceAccess> accesses,
                          std::vector<RenderResourceAccess> extra) {
        accesses.insert(accesses.end(), extra.begin(), extra.end());
        declaration.AddPass(name, std::move(accesses), [] {});
    };
    const auto join = [](std::vector<RenderResourceAccess> first, const std::vector<RenderResourceAccess>& second) {
        first.insert(first.end(), second.begin(), second.end());
        return first;
    };
    using U = RenderResourceUsage;
    const auto fxaa = renderer::bbkey::FXAA_INPUT.name;
    const auto post = renderer::bbkey::POST_PROCESS_INPUT.name;
    const auto reactive = renderer::bbkey::PARTICLE_REACTIVE_VALID.name;
    const auto optional = RenderResourceAccessPurpose::OPTIONAL_READ;

    pass("Particle", { { "HDR", U::ReadWrite } }, {});
    pass("ParticleReactive", { { "HDR", U::ReadWrite } }, bb(reactive, U::Write));
    pass("Velocity", { { "Velocity", U::Write } }, {});
    pass("Bloom", { { "HDR", U::Read }, { "Bloom", U::Write } }, {});
    pass("Composite", { { "HDR", U::Read }, { "Bloom", U::Read }, { "LDR", U::Write } },
        join(bb(fxaa, U::Write), bb(post, U::Write)));
    pass("Taa", { { "LDR", U::ReadWrite }, { "HDR", U::Read }, { "Velocity", U::Read } },
        join(join(bb(reactive, U::Read, optional), bb(fxaa, U::Write)), bb(post, U::Write)));
    pass("Custom0", { { "LDR", U::Read }, { "CustomA", U::Write } },
        join(bb(post, U::ReadWrite), bb(fxaa, U::Write)));
    pass("Custom1", { { "CustomA", U::Read }, { "CustomB", U::Write } },
        join(bb(post, U::ReadWrite), bb(fxaa, U::Write)));
    pass("SelectionOutline", { { "CustomB", U::Read }, { "SelectionMask", U::Read }, { "HDR", U::Read }, { "Outline", U::Write } },
        join(bb(post, U::Read, optional), bb(fxaa, U::Write)));
    pass("Output", { { "Outline", U::Read }, { "Out", U::Write } }, bb(fxaa, U::Read, optional));
    declaration.AddPass("SelectionMask", std::vector<RenderResourceAccess>{ { "SelectionMask", U::Write } }, [] {});
    declaration.SetOutputs({ "Out" });
}

} // namespace

class RenderGraphPlannerTest : public testkit::Fixture {};

/// @brief 生産者を後ろに登録しても、依存に従って並べる。パス本体は呼ばない。
TEST_F(RenderGraphPlannerTest, OrdersByDependencyWithoutRunningPasses)
{
    RenderGraphDeclaration declaration;
    declaration.AddPass("Consumer", {"HDR"}, {"Out"}, [] { ADD_FAILURE(); });
    declaration.AddPass("Producer", {}, {"HDR"}, [] { ADD_FAILURE(); });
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

/// @brief 寿命が重ならない同型の一時資源はヒープの同じ位置に置かれる。
TEST_F(RenderGraphPlannerTest, PlacesTransientResourcesWithDisjointLifetimesAtTheSameOffset)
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

    int heapT0 = -2;
    int heapT1 = -3;
    uint64_t offsetT0 = 1;
    uint64_t offsetT1 = 2;
    for (const auto& lifetime : report.lifetimes) {
        if (lifetime.name == "T0") {
            heapT0 = lifetime.heapIndex;
            offsetT0 = lifetime.heapOffset;
        }
        if (lifetime.name == "T1") {
            heapT1 = lifetime.heapIndex;
            offsetT1 = lifetime.heapOffset;
        }
    }
    EXPECT_GE(heapT0, 0);
    EXPECT_EQ(heapT0, heapT1);
    EXPECT_EQ(offsetT0, offsetT1);
    // ヒープは 1 資源ぶんの大きさで足りる。
    ASSERT_EQ(report.heaps.size(), 1u);
    EXPECT_EQ(report.heaps[0].resourceCount, 2u);
}

/// @brief 共有してよい資源はビューをまたいで共有するヒープへ、共有しない資源 (allowAliasing = false) はこのビュー専用のヒープへ分かれる。
TEST_F(RenderGraphPlannerTest, SplitsSharedAndPrivateHeaps)
{
    RenderGraphDeclaration declaration;
    declaration.DeclareResource("Shared", TransientRT());
    auto keep = TransientRT();
    keep.allowAliasing = false;
    declaration.DeclareResource("Keep", keep);
    declaration.AddPass("P0", {}, { "Shared", "Keep" }, [] {});
    declaration.AddPass("P1", { "Shared", "Keep" }, { "Out" }, [] {});
    declaration.SetOutputs({ "Out" });

    RenderGraphPlanner planner;
    RenderGraphExecutionReport report;
    ASSERT_TRUE(planner.Plan(declaration, report));

    ASSERT_EQ(report.heaps.size(), 2u);
    EXPECT_TRUE(report.heaps[0].shared) << "共有するヒープが先に並ぶ";
    EXPECT_FALSE(report.heaps[1].shared);
    for (const auto& lifetime : report.lifetimes) {
        if (lifetime.name == "Shared") {
            EXPECT_EQ(lifetime.heapIndex, 0);
            EXPECT_EQ(lifetime.heapOffset, 0u) << "共有ヒープの配置は位置 0 から詰める";
        }
        if (lifetime.name == "Keep") {
            EXPECT_EQ(lifetime.heapIndex, 1);
            EXPECT_EQ(lifetime.heapOffset, 0u);
        }
    }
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

/// @brief ポストプロセスのチェーン結果をブラックボードで渡す申告を足しても、実行順は変わらない (どの方針でも)。
TEST_F(RenderGraphPlannerTest, PostProcessBlackboardInputsKeepTheExecutionOrder)
{
    for (const auto mode : { RenderGraphScheduleMode::RegistrationOrder, RenderGraphScheduleMode::MinimizeLifetimes }) {
        RenderGraphDeclaration plain;
        DeclarePostProcessChain(plain, false);
        RenderGraphDeclaration withKeys;
        DeclarePostProcessChain(withKeys, true);

        RenderGraphPlanner planner;
        planner.SetScheduleMode(mode);
        RenderGraphExecutionReport plainReport;
        RenderGraphExecutionReport keyedReport;
        ASSERT_TRUE(planner.Plan(plain, plainReport));
        ASSERT_TRUE(planner.Plan(withKeys, keyedReport));
        EXPECT_EQ(NamesOf(withKeys, keyedReport.executionOrder), NamesOf(plain, plainReport.executionOrder));
        EXPECT_TRUE(keyedReport.culledPasses.empty());
    }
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
