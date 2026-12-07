/// @file    RenderBlackboardTests.cpp
/// @brief   RenderGraph の型付きブラックボードの宣言・順序・検査を固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note デバイス不要。キーの読み書き、書き手→読み手の順序、書き手が無い読みの失敗、任意読み、PassResources 経由のアクセスを確かめる。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/Resources/PassResources.hpp>
#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>

#include <functional>
#include <string>
#include <vector>

namespace fbzz::tests {
namespace {

using RG = renderer::RenderGraph;

inline constexpr renderer::BlackboardKey<int> TEST_COUNT{ "testCount" };
inline constexpr renderer::BlackboardKey<bool> TEST_FLAG{ "testFlag" };

/// @brief パスの申告を組み立てる。
/// @param[in] configure PassBuilder へ申告する処理。
std::vector<renderer::RenderResourceAccess> Declare(const std::function<void(renderer::PassBuilder&)>& configure)
{
    renderer::PassBuilder builder;
    configure(builder);
    return builder.Accesses();
}

} // namespace

class RenderBlackboardTest : public testkit::Fixture {};

/// @brief 書かれていないキーは型の既定値を返し、書いた値を読める。
TEST_F(RenderBlackboardTest, UnwrittenKeysReadAsDefaultAndWrittenValuesAreKept)
{
    renderer::RenderBlackboard board;
    EXPECT_FALSE(board.Has(TEST_COUNT));
    EXPECT_EQ(board.Value(TEST_COUNT), 0);
    EXPECT_FALSE(board.Value(TEST_FLAG));

    board.Set(TEST_COUNT, 7);
    board.Get(TEST_FLAG) = true;
    EXPECT_TRUE(board.Has(TEST_COUNT));
    EXPECT_EQ(board.Value(TEST_COUNT), 7);
    EXPECT_TRUE(board.Value(TEST_FLAG));

    board.Clear();
    EXPECT_FALSE(board.Has(TEST_COUNT));
    EXPECT_EQ(board.Value(TEST_COUNT), 0);
}

/// @brief PassBuilder の申告は "bb:" を前置した資源名として Read/Write に載る。
TEST_F(RenderBlackboardTest, BuilderDeclaresBlackboardKeysAsPrefixedResources)
{
    const auto accesses = Declare([](renderer::PassBuilder& builder) {
        builder.WriteBlackboard(TEST_COUNT).ReadBlackboard(TEST_FLAG).ReadBlackboardIfWritten(TEST_FLAG);
    });
    ASSERT_EQ(accesses.size(), 3u);
    EXPECT_EQ(accesses[0].name, "bb:testCount");
    EXPECT_EQ(accesses[0].usage, renderer::RenderResourceUsage::Write);
    EXPECT_EQ(accesses[1].name, "bb:testFlag");
    EXPECT_EQ(accesses[1].usage, renderer::RenderResourceUsage::Read);
    EXPECT_EQ(accesses[2].purpose, renderer::RenderResourceAccessPurpose::OPTIONAL_READ);
}

/// @brief 読み手を先に登録しても、書き手が先に実行される。
TEST_F(RenderBlackboardTest, WriterRunsBeforeReaderEvenWhenRegisteredAfter)
{
    RG graph;
    std::vector<std::string> order;
    graph.Declaration().AddPass("Reader",
        Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboard(TEST_COUNT); }),
        [&] { order.push_back("Reader"); });
    graph.Declaration().AddPass("Writer",
        Declare([](renderer::PassBuilder& builder) { builder.WriteBlackboard(TEST_COUNT); }),
        [&] { order.push_back("Writer"); });

    ASSERT_TRUE(graph.Plan());
    ASSERT_TRUE(graph.Execute());
    ASSERT_EQ(order.size(), 2u);
    EXPECT_EQ(order[0], "Writer");
    EXPECT_EQ(order[1], "Reader");
}

/// @brief 書き手が 1 つも居ない必須の読みは Plan の失敗になる。
TEST_F(RenderBlackboardTest, ReadWithoutAnyWriterFailsThePlan)
{
    RG graph;
    graph.Declaration().AddPass("Reader",
        Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboard(TEST_COUNT); }),
        [] {});
    EXPECT_FALSE(graph.Plan());
}

/// @brief 任意読みは書き手が居なくても Plan が通り、書き手が居れば順序を守る。
TEST_F(RenderBlackboardTest, OptionalReadPassesWithoutWriterAndKeepsOrderWithWriter)
{
    {
        RG graph;
        graph.Declaration().AddPass("Reader",
            Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboardIfWritten(TEST_FLAG); }),
            [] {});
        EXPECT_TRUE(graph.Plan());
    }
    {
        RG graph;
        std::vector<std::string> order;
        graph.Declaration().AddPass("Reader",
            Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboardIfWritten(TEST_FLAG); }),
            [&] { order.push_back("Reader"); });
        graph.Declaration().AddPass("Writer",
            Declare([](renderer::PassBuilder& builder) { builder.WriteBlackboard(TEST_FLAG); }),
            [&] { order.push_back("Writer"); });
        ASSERT_TRUE(graph.Plan());
        ASSERT_TRUE(graph.Execute());
        ASSERT_EQ(order.size(), 2u);
        EXPECT_EQ(order[0], "Writer");
    }
}

/// @brief 書き手が複数のとき、順序は登録順で決まる (資源の世代と同じ)。
TEST_F(RenderBlackboardTest, MultipleWritersAreOrderedByRegistration)
{
    RG graph;
    std::vector<std::string> order;
    graph.Declaration().AddPass("WriterB",
        Declare([](renderer::PassBuilder& builder) { builder.WriteBlackboard(TEST_COUNT); }),
        [&] { order.push_back("WriterB"); });
    graph.Declaration().AddPass("WriterA",
        Declare([](renderer::PassBuilder& builder) { builder.WriteBlackboard(TEST_COUNT); }),
        [&] { order.push_back("WriterA"); });
    graph.Declaration().AddPass("Reader",
        Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboard(TEST_COUNT); }),
        [&] { order.push_back("Reader"); });

    ASSERT_TRUE(graph.Plan());
    ASSERT_TRUE(graph.Execute());
    ASSERT_EQ(order.size(), 3u);
    EXPECT_EQ(order[0], "WriterB");
    EXPECT_EQ(order[1], "WriterA");
    EXPECT_EQ(order[2], "Reader");
}

/// @brief ブラックボードは GPU 資源ではないので、寿命の解析に現れない。
TEST_F(RenderBlackboardTest, BlackboardKeysAreExcludedFromResourceLifetimes)
{
    RG graph;
    graph.Declaration().AddPass("Writer",
        Declare([](renderer::PassBuilder& builder) { builder.WriteBlackboard(TEST_COUNT); }),
        [] {});
    graph.Declaration().AddPass("Reader",
        Declare([](renderer::PassBuilder& builder) { builder.ReadBlackboard(TEST_COUNT); }),
        [] {});
    ASSERT_TRUE(graph.Plan());
    EXPECT_TRUE(graph.GetLastReport().lifetimes.empty());
}

/// @brief PassResources::Blackboard は渡されたブラックボードを読み書きし、未申告のキーは検出できる。
TEST_F(RenderBlackboardTest, PassResourcesReadsAndWritesTheSharedBoard)
{
    const auto accesses = Declare([](renderer::PassBuilder& builder) { builder.ReadWriteBlackboard(TEST_COUNT); });
    renderer::RenderResourceRegistry registry;
    renderer::RenderBlackboard board;
    board.Set(TEST_COUNT, 3);

    const renderer::PassResources resources(registry, accesses, "TestPass", &board);
    EXPECT_TRUE(resources.IsBlackboardDeclared(TEST_COUNT.name));
    EXPECT_FALSE(resources.IsBlackboardDeclared(TEST_FLAG.name));
    EXPECT_EQ(resources.Blackboard(TEST_COUNT), 3);
    resources.Blackboard(TEST_COUNT) = 9;
    EXPECT_EQ(board.Value(TEST_COUNT), 9);
}

} // namespace fbzz::tests
