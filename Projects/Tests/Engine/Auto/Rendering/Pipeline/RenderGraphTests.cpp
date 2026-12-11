/// @file    RenderGraphTests.cpp
/// @brief   RenderGraph の実行順・デッドパスカリング・依存エラーの契約を検証する。
/// @author  Hasegawa Jin
/// @date    2026-09-10
///
/// RenderGraph は GPU を触らない純粋な依存解決器 (ResourceHandle も ResourceManager も
/// include していない) なので、デバイス無しで契約を固定できる。
///
/// 実行順は «申告された依存» から導かれる。登録順が持つ役目は 2 つだけ:
///   1. 同じリソースへ複数のパスが書くときの世代の順序 (Sky は Geometry の上に描く)
///   2. 依存が何も言っていないときのタイブレーク
/// どちらも意図であって偶然ではないので、そこは登録順に従う。それ以外は依存が決めるため、
/// 生産者を消費者より後ろに登録しても正しく並ぶ。
///
/// 併せて «申告が正しい限り実行順は登録順に一致する» ことも固定する。既存のパイプラインが
/// スケジューラーの導入で動かないことの根拠がこれ。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using RG = renderer::RenderGraph;

/// 実行順をパス名で受け取る。index のままだと失敗メッセージから何も読めない。
std::vector<std::string> OrderedNames(const RG& graph)
{
    std::vector<std::string> names;
    for (const size_t index : graph.GetLastReport().executionOrder)
        names.push_back(graph.Declaration().Passes()[index].name);
    return names;
}

std::vector<std::string> CulledNames(const RG& graph)
{
    std::vector<std::string> names;
    for (const size_t index : graph.GetLastReport().culledPasses)
        names.push_back(graph.Declaration().Passes()[index].name);
    return names;
}

void AddPass(RG& graph,
             std::string_view name,
             std::initializer_list<std::string_view> reads,
             std::initializer_list<std::string_view> writes,
             bool allowCulling = true)
{
    graph.Declaration().AddPass(name, reads, writes, [] {}, allowCulling);
}

renderer::RenderGraphResourceDesc TransientRT(uint32_t width = 1920, uint32_t height = 1080)
{
    return renderer::RenderGraphResourceDesc{ renderer::RenderGraphResourceKind::RenderTarget, width, height,
                             renderer::Format::RGBA16F, 1, true, false, true };
}

/// external か !transient が «外から持ち込まれた» の印。producer が居なくても読める。
renderer::RenderGraphResourceDesc ImportedRT(uint32_t width = 1920, uint32_t height = 1080)
{
    return renderer::RenderGraphResourceDesc{ renderer::RenderGraphResourceKind::RenderTarget, width, height,
                             renderer::Format::RGBA16F, 1, true, true, false };
}

} // namespace

class RenderGraphTest : public testkit::Fixture {};

/// @brief Capture hook runs after profiling and before the next overwrite.
TEST_F(RenderGraphTest, CaptureHookRunsAfterProfilingAndBeforeTheNextOverwrite)
{
    RG graph;
    int imageValue = 0;
    bool gpuActive = false;
    std::vector<int> captured;
    graph.Declaration().AddPass("Opaque", {}, {"HDR"}, [&] { imageValue = 7; });
    graph.Declaration().AddPass("Unused", {}, {"UnusedImage"}, [&] { ADD_FAILURE(); });
    graph.Declaration().AddPass("Transparent", {"HDR"}, {"HDR"}, [&] { imageValue = 42; });
    graph.Declaration().AddPass("Composite", { "HDR" }, { "Output" }, [] {});
    graph.Declaration().SetOutputs({ "Output" });
    graph.Executor().SetGpuProfilerHooks([&](std::string_view) { gpuActive = true; },
        [&](std::string_view) { gpuActive = false; });
    graph.Executor().SetPassCompletedHook([&](size_t index) {
        EXPECT_FALSE(gpuActive);
        EXPECT_NE(index, 1u);
        EXPECT_EQ(graph.GetLastReport().profiles.size(), captured.size() + 1);
        captured.push_back(imageValue);
    });

    ASSERT_TRUE(graph.Execute());
    EXPECT_EQ(captured, (std::vector<int>{ 7, 42, 42 }));
    EXPECT_EQ(graph.GetLastReport().culledPasses, (std::vector<size_t>{ 1 }));
}

/// @brief Failed plan does not invoke capture hook.
TEST_F(RenderGraphTest, FailedPlanDoesNotInvokeCaptureHook)
{
    RG graph;
    bool captured = false;
    graph.Declaration().AddPass("A", { "B" }, { "A" }, [] {});
    graph.Declaration().AddPass("B", { "A" }, { "B" }, [] {});
    graph.Declaration().SetOutputs({ "A" });
    graph.Executor().SetPassCompletedHook([&](size_t) { captured = true; });
    EXPECT_FALSE(graph.Execute());
    EXPECT_FALSE(captured);
}

/// @name 実行順

/// @brief Executes live passes in registration order.
TEST_F(RenderGraphTest, ExecutesLivePassesInRegistrationOrder)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Bloom", { "HDR" }, { "Bloom" });
    AddPass(graph, "Composite", { "HDR", "Bloom" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "Geometry", "Bloom", "Composite" }));
}

/// @brief Keeps relative order of existing passes when another is inserted.
TEST_F(RenderGraphTest, KeepsRelativeOrderOfExistingPassesWhenAnotherIsInserted)
{
    // 「追加順 = 優先度」の約束。ここが崩れると、パスを 1 本足しただけで
    // 無関係なパスの相対順序が入れ替わり、絵が静かに変わる。
    const auto orderWith = [](bool withExtra) {
        RG graph;
        graph.Declaration().DeclareResource("HDR", TransientRT());
        graph.Declaration().DeclareResource("Output", ImportedRT());
        AddPass(graph, "Geometry", {}, { "HDR" });
        if (withExtra)
            AddPass(graph, "Decal", { "HDR" }, { "HDR" });
        AddPass(graph, "Particle", { "HDR" }, { "HDR" });
        AddPass(graph, "Composite", { "HDR" }, { "Output" });
        graph.Declaration().SetOutputs({ "Output" });
        EXPECT_TRUE(graph.Plan());
        return OrderedNames(graph);
    };

    const std::vector<std::string> without = orderWith(false);
    const std::vector<std::string> with    = orderWith(true);

    EXPECT_EQ(without, (std::vector<std::string>{ "Geometry", "Particle", "Composite" }));
    EXPECT_EQ(with,
              (std::vector<std::string>{ "Geometry", "Decal", "Particle", "Composite" }));
}

/// @brief Produces identical order across repeated plans.
TEST_F(RenderGraphTest, ProducesIdenticalOrderAcrossRepeatedPlans)
{
    // producer / readersSinceLastWrite / byName が unordered_map を経由するので、
    // 実装が «たまたま» 決まった順に依存していると、ここで揺れる。
    RG graph;
    graph.Declaration().DeclareResource("A", TransientRT());
    graph.Declaration().DeclareResource("B", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "MakeA", {}, { "A" });
    AddPass(graph, "MakeB", {}, { "B" });
    AddPass(graph, "Combine", { "A", "B" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());
    const std::vector<std::string> first = OrderedNames(graph);
    ASSERT_TRUE(graph.Plan());
    const std::vector<std::string> second = OrderedNames(graph);

    EXPECT_EQ(first, second);
}

/// @name ハザード

/// @brief Does not deadlock when a pass reads and writes the same resource.
TEST_F(RenderGraphTest, DoesNotDeadlockWhenAPassReadsAndWritesTheSameResource)
{
    // ReadWrite は RAW と WAR の両方の辺を張るが、自分自身への辺は張ってはいけない。
    // 張ると indegree が 0 に戻らず、そのパスが実行順から丸ごと落ちる。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    graph.Declaration().AddPass("Tonemap",
                  { renderer::RenderResourceAccess{ "HDR", renderer::RenderResourceUsage::ReadWrite } },
                  [] {});
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "Geometry", "Tonemap", "Present" }));
}

/// @brief Orders overwriting pass after every reader of the previous generation.
TEST_F(RenderGraphTest, OrdersOverwritingPassAfterEveryReaderOfThePreviousGeneration)
{
    // WAR: HDR を読む Bloom / SSAO を追い越して HDR を上書きしてはいけない。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Bloom", { "HDR" }, { "Bloom" });
    AddPass(graph, "SSAO", { "HDR" }, { "SSAO" });
    AddPass(graph, "Overwrite", { "Bloom", "SSAO" }, { "HDR" });
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    const std::vector<std::string> order = OrderedNames(graph);
    const auto indexOf = [&order](std::string_view name) {
        return std::find(order.begin(), order.end(), name) - order.begin();
    };
    EXPECT_LT(indexOf("Bloom"), indexOf("Overwrite"));
    EXPECT_LT(indexOf("SSAO"), indexOf("Overwrite"));
}

/// @name カリング

/// @brief Culls passes that no output depends on.
TEST_F(RenderGraphTest, CullsPassesThatNoOutputDependsOn)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Unused", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Orphan", {}, { "Unused" });
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(CulledNames(graph), (std::vector<std::string>{ "Orphan" }));
    EXPECT_EQ(OrderedNames(graph), (std::vector<std::string>{ "Geometry", "Present" }));
}

/// @brief Keeps passes that opted out of culling even when unreachable.
TEST_F(RenderGraphTest, KeepsPassesThatOptedOutOfCullingEvenWhenUnreachable)
{
    // 外部副作用だけが目的のパス (IBL の BRDF LUT 焼き付けなど) の受け皿。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "BakeLut", {}, {}, /*allowCulling=*/false);
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_TRUE(CulledNames(graph).empty());
    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "Geometry", "BakeLut", "Present" }));
}

/// @brief Keeps every pass when no output is declared.
TEST_F(RenderGraphTest, KeepsEveryPassWhenNoOutputIsDeclared)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Orphan", {}, { "Unused" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_TRUE(CulledNames(graph).empty());
    EXPECT_EQ(OrderedNames(graph), (std::vector<std::string>{ "Geometry", "Orphan" }));
}

/// @name エラー

/// @brief Rejects plan when no live pass writes a required output.
TEST_F(RenderGraphTest, RejectsPlanWhenNoLivePassWritesARequiredOutput)
{
    // 実際に起きた不具合の回帰。Composite の «出力先を LDR にするか Output にするか» の
    // 判定が RenderSystem 側とパス側で食い違うと、Output を誰も書かないフレームになる。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("LDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Composite", { "HDR" }, { "LDR" });
    graph.Declaration().SetOutputs({ "Output" });

    std::string logged;
    graph.Planner().SetDebugLogHook([&logged](const char* message) { logged = message; });

    EXPECT_FALSE(graph.Plan());
    EXPECT_NE(logged.find("Output"), std::string::npos);
}

/// @brief Rejects plan when a read resource has no producer and is not imported.
TEST_F(RenderGraphTest, RejectsPlanWhenAReadResourceHasNoProducerAndIsNotImported)
{
    RG graph;
    graph.Declaration().DeclareResource("Missing", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Present", { "Missing" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    std::string logged;
    graph.Planner().SetDebugLogHook([&logged](const char* message) { logged = message; });

    EXPECT_FALSE(graph.Plan());
    EXPECT_NE(logged.find("Missing"), std::string::npos);
}

/// @brief Ignores unresolved reads of passes that get culled.
TEST_F(RenderGraphTest, IgnoresUnresolvedReadsOfPassesThatGetCulled)
{
    // 申告を契約にするのは «実際に実行されるパス» だけ。刈られるパスの申告漏れで
    // Plan 全体を落とすと、設定を 1 つ切った途端に画面が出なくなる。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Missing", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Orphan", { "Missing" }, { "Unused" });
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(CulledNames(graph), (std::vector<std::string>{ "Orphan" }));
}

/// @brief Allows reading an imported resource without any producer.
TEST_F(RenderGraphTest, AllowsReadingAnImportedResourceWithoutAnyProducer)
{
    RG graph;
    graph.Declaration().DeclareResource("History", ImportedRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Resolve", { "History" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    EXPECT_TRUE(graph.Plan());
}

/// @brief Schedules producer before consumer even when registered later.
TEST_F(RenderGraphTest, SchedulesProducerBeforeConsumerEvenWhenRegisteredLater)
{
    // 登録順は正しいトポロジカル順でなくてよい。依存が順序を決める。
    RG graph;
    graph.Declaration().DeclareResource("Shadow", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Present", { "Shadow" }, { "Output" });
    AddPass(graph, "ShadowMap", {}, { "Shadow" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(OrderedNames(graph), (std::vector<std::string>{ "ShadowMap", "Present" }));
}

/// @brief Culls independently of registration order.
TEST_F(RenderGraphTest, CullsIndependentlyOfRegistrationOrder)
{
    // 生存判定も «後ろから前へ 1 回» の走査ではなく、出力から辿れるかで決まる。
    // 消費者より後ろに登録された生産者が刈られてはいけない。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Unused", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    AddPass(graph, "Orphan", {}, { "Unused" });
    AddPass(graph, "Geometry", {}, { "HDR" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(CulledNames(graph), (std::vector<std::string>{ "Orphan" }));
    EXPECT_EQ(OrderedNames(graph), (std::vector<std::string>{ "Geometry", "Present" }));
}

/// @brief Rejects plan when passes form a cycle.
TEST_F(RenderGraphTest, RejectsPlanWhenPassesFormACycle)
{
    // 並べ替えができるようになった以上、循環は本当に作れる。
    // 無限ループにならず false を返すこと。
    RG graph;
    graph.Declaration().DeclareResource("Encoded", TransientRT());
    graph.Declaration().DeclareResource("Decoded", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Encode", { "Decoded" }, { "Encoded" });
    AddPass(graph, "Decode", { "Encoded" }, { "Decoded" });
    AddPass(graph, "Present", { "Decoded" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    std::string logged;
    graph.Planner().SetDebugLogHook([&logged](const char* message) { logged = message; });

    EXPECT_FALSE(graph.Plan());
    EXPECT_NE(logged.find("cycle"), std::string::npos);
}

/// @brief Linearises mutually dependent passes by write generation.
TEST_F(RenderGraphTest, LinearisesMutuallyDependentPassesByWriteGeneration)
{
    // 相互参照«に見える»構成でも循環にはならない。依存辺は必ず自分より前に登録された
    // パスへ向かうので、A→B と B→A が同時に張られることが構造的に起きないため。
    // 「循環でグラフが止まる」を心配しなくてよい根拠をここに固定する。
    RG graph;
    graph.Declaration().DeclareResource("A", TransientRT());
    graph.Declaration().DeclareResource("B", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Seed", {}, { "A", "B" });
    AddPass(graph, "First", { "A" }, { "B" });
    AddPass(graph, "Second", { "B" }, { "A" });
    AddPass(graph, "Present", { "A" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "Seed", "First", "Second", "Present" }));
}

/// @name 並べ替えの方針

namespace {

/// 独立した 2 本の鎖が最後に合流する形。依存は «MakeX より後に UseX» としか
/// 言っていないので、2 本をどう混ぜるかはスケジューラーの自由になる。
void BuildTwoIndependentChains(RG& graph)
{
    graph.Declaration().DeclareResource("A", TransientRT());
    graph.Declaration().DeclareResource("B", TransientRT());
    graph.Declaration().DeclareResource("Out1", TransientRT());
    graph.Declaration().DeclareResource("Out2", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "MakeA", {}, { "A" });
    AddPass(graph, "MakeB", {}, { "B" });
    AddPass(graph, "UseA", { "A" }, { "Out1" });
    AddPass(graph, "UseB", { "B" }, { "Out2" });
    AddPass(graph, "Combine", { "Out1", "Out2" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });
}

} // namespace

/// @brief Falls back to registration order when dependencies leave the choice open.
TEST_F(RenderGraphTest, FallsBackToRegistrationOrderWhenDependenciesLeaveTheChoiceOpen)
{
    RG graph;
    BuildTwoIndependentChains(graph);

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(graph.Planner().GetScheduleMode(), renderer::RenderGraphScheduleMode::RegistrationOrder);
    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "MakeA", "MakeB", "UseA", "UseB", "Combine" }));
}

/// @brief Interleaves chains to shorten lifetimes under minimize lifetimes.
TEST_F(RenderGraphTest, InterleavesChainsToShortenLifetimesUnderMinimizeLifetimes)
{
    // A は UseA で死ぬ。先に UseA まで走らせてしまえば、B を作る時点で A は既に居ない。
    // 登録順のままだと A と B が同時に生きる区間ができる。
    RG graph;
    BuildTwoIndependentChains(graph);
    graph.Planner().SetScheduleMode(renderer::RenderGraphScheduleMode::MinimizeLifetimes);

    ASSERT_TRUE(graph.Plan());

    EXPECT_EQ(OrderedNames(graph),
              (std::vector<std::string>{ "MakeA", "UseA", "MakeB", "UseB", "Combine" }));
}

/// @brief Keeps write generation order regardless of policy.
TEST_F(RenderGraphTest, KeepsWriteGenerationOrderRegardlessOfPolicy)
{
    // 同じリソースへの書き込み順は «意図» なので、どの方針でも動かしてはいけない。
    // Sky は Geometry の上に描く。入れ替わったら絵が変わる。
    const auto orderUnder = [](renderer::RenderGraphScheduleMode policy) {
        RG graph;
        graph.Declaration().DeclareResource("HDR", TransientRT());
        graph.Declaration().DeclareResource("Side", TransientRT());
        graph.Declaration().DeclareResource("Output", ImportedRT());
        AddPass(graph, "Geometry", {}, { "HDR" });
        AddPass(graph, "MakeSide", {}, { "Side" });
        AddPass(graph, "Sky", { "HDR" }, { "HDR" });
        AddPass(graph, "Composite", { "HDR", "Side" }, { "Output" });
        graph.Declaration().SetOutputs({ "Output" });
        graph.Planner().SetScheduleMode(policy);
        EXPECT_TRUE(graph.Plan());
        return OrderedNames(graph);
    };

    for (const renderer::RenderGraphScheduleMode policy : { renderer::RenderGraphScheduleMode::RegistrationOrder,
                                             renderer::RenderGraphScheduleMode::MinimizeLifetimes }) {
        const std::vector<std::string> order = orderUnder(policy);
        const auto indexOf = [&order](std::string_view name) {
            return std::find(order.begin(), order.end(), name) - order.begin();
        };
        EXPECT_LT(indexOf("Geometry"), indexOf("Sky"));
    }
}

/// @brief Agrees between policies when the order is fully constrained.
TEST_F(RenderGraphTest, AgreesBetweenPoliciesWhenTheOrderIsFullyConstrained)
{
    // 依存が一本道なら方針は結果に影響しない。
    const auto orderUnder = [](renderer::RenderGraphScheduleMode policy) {
        RG graph;
        graph.Declaration().DeclareResource("A", TransientRT());
        graph.Declaration().DeclareResource("B", TransientRT());
        graph.Declaration().DeclareResource("Output", ImportedRT());
        AddPass(graph, "First", {}, { "A" });
        AddPass(graph, "Second", { "A" }, { "B" });
        AddPass(graph, "Third", { "B" }, { "Output" });
        graph.Declaration().SetOutputs({ "Output" });
        graph.Planner().SetScheduleMode(policy);
        EXPECT_TRUE(graph.Plan());
        return OrderedNames(graph);
    };

    EXPECT_EQ(orderUnder(renderer::RenderGraphScheduleMode::RegistrationOrder),
              orderUnder(renderer::RenderGraphScheduleMode::MinimizeLifetimes));
}

/// @name 構成テキスト

/// @brief Describes execution order culled passes and lifetimes.
TEST_F(RenderGraphTest, DescribesExecutionOrderCulledPassesAndLifetimes)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT(1920, 1080));
    graph.Declaration().DeclareResource("Unused", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Orphan", {}, { "Unused" });
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Plan());
    const std::string described = graph.DescribeLastPlan();

    EXPECT_NE(described.find("policy RegistrationOrder"), std::string::npos);
    EXPECT_NE(described.find("pass 0 Geometry"), std::string::npos);
    EXPECT_NE(described.find("pass 1 Present"), std::string::npos);
    EXPECT_NE(described.find("culled Orphan"), std::string::npos);
    EXPECT_NE(described.find("res HDR first=0 last=1 heap=0 offset=0"),
              std::string::npos);
    EXPECT_NE(described.find("kind=RenderTarget size=1920x1080"), std::string::npos);
    EXPECT_NE(described.find("res Output first=1 last=1 kind="), std::string::npos);
}

/// @brief Omits timing from the description so diffs stay stable.
TEST_F(RenderGraphTest, OmitsTimingFromTheDescriptionSoDiffsStayStable)
{
    // 計測値が混ざるとフレームごとに差分が出て、順序の変化が埋もれる。
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, { "HDR" });
    AddPass(graph, "Present", { "HDR" }, { "Output" });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Execute());
    ASSERT_FALSE(graph.GetLastReport().profiles.empty());
    const std::string first = graph.DescribeLastPlan();
    ASSERT_TRUE(graph.Execute());
    const std::string second = graph.DescribeLastPlan();

    // 2 回実行すれば計測値は必ず違う。それでもテキストが一致することが «入っていない» 証拠。
    EXPECT_EQ(first, second);
}

/// @name Execute

/// @brief Invokes callbacks of live passes only and in execution order.
TEST_F(RenderGraphTest, InvokesCallbacksOfLivePassesOnlyAndInExecutionOrder)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Unused", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());

    std::vector<std::string> invoked;
    graph.Declaration().AddPass("Geometry", {}, {"HDR"}, [&invoked] { invoked.push_back("Geometry"); });
    graph.Declaration().AddPass("Orphan", {}, {"Unused"}, [&invoked] { invoked.push_back("Orphan"); });
    graph.Declaration().AddPass("Present", {"HDR"}, {"Output"}, [&invoked] { invoked.push_back("Present"); });
    graph.Declaration().SetOutputs({ "Output" });

    ASSERT_TRUE(graph.Execute());

    EXPECT_EQ(invoked, (std::vector<std::string>{ "Geometry", "Present" }));
}

/// @brief 同じグラフへ異なるフレームの実行処理を渡せる。
TEST_F(RenderGraphTest, ReusedGraphExecutesCurrentFrameCallbacks)
{
    RG graph;
    graph.Declaration().DeclareResource("HDR", TransientRT());
    graph.Declaration().DeclareResource("Output", ImportedRT());
    AddPass(graph, "Geometry", {}, {"HDR"});
    AddPass(graph, "Present", {"HDR"}, {"Output"});
    graph.Declaration().SetOutputs({"Output"});
    ASSERT_TRUE(graph.Plan());
    const auto* plannedOrder = graph.GetLastReport().executionOrder.data();

    std::vector<size_t> firstFrame;
    ASSERT_TRUE(graph.Execute([&](size_t index) { firstFrame.push_back(index); }));
    EXPECT_EQ(firstFrame, (std::vector<size_t>{0, 1}));

    std::vector<size_t> secondFrame;
    ASSERT_TRUE(graph.Execute([&](size_t index) { secondFrame.push_back(index + 2); }));
    EXPECT_EQ(secondFrame, (std::vector<size_t>{2, 3}));
    EXPECT_EQ(graph.GetLastReport().executionOrder.data(), plannedOrder);
    EXPECT_EQ(graph.GetLastReport().profiles.size(), 2u);
}

} /// @note namespace fbzz::tests
