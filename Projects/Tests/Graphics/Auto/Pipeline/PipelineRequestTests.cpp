/// @file    PipelineRequestTests.cpp
/// @brief   PSO の要求・一括作成・探索と、描画中の遅延作成の検出を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include "Renderer/State/PipelineRequestBook.hpp"

#include <functional>
#include <string>

namespace fbzz::tests {
namespace {

using renderer::PipelineRequest;
using renderer::PipelineRequestSink;

/// @brief GPU を使わずに台帳を検証するための鍵。値そのものが PSO の識別子になる。
struct FakeKey {
    int shader = 0; ///< シェーダーの識別子。
    int state = 0; ///< PSO 記述の識別子。
    bool operator==(const FakeKey&) const = default;
};

struct FakeKeyHash {
    size_t operator()(const FakeKey& key) const { return std::hash<int>{}(key.shader * 1000 + key.state); }
};

using FakeBook = renderer::PipelineRequestBook<FakeKey, FakeKeyHash, std::string, int>;

class PipelineRequestTest : public testkit::Fixture {
protected:
    /// @brief 作成関数。failKeys に入る shader は失敗させ、作成回数を数える。
    bool Build(const FakeKey& key, const std::string&, int& out)
    {
        ++buildCalls;
        if (key.shader == failShader) {
            return false;
        }
        out = key.shader * 10 + key.state;
        return true;
    }

    auto Builder()
    {
        return [this](const FakeKey& key, const std::string& payload, int& out) { return Build(key, payload, out); };
    }

    int buildCalls = 0; ///< 作成関数が呼ばれた回数。
    int failShader = -1; ///< この shader の作成を失敗させる。-1 は失敗なし。
};

TEST_F(PipelineRequestTest, FlushBuildsRequestedPipelineAndFindReturnsIt)
{
    FakeBook book;
    EXPECT_EQ(book.Find({1, 2}), nullptr);
    EXPECT_TRUE(book.Request({1, 2}, "a") == FakeBook::RequestResult::QUEUED);
    // Flush の前は未準備。Find は作らない。
    EXPECT_EQ(book.Find({1, 2}), nullptr);
    EXPECT_EQ(buildCalls, 0);

    const auto report = book.Flush(Builder());
    EXPECT_EQ(report.built, 1u);
    EXPECT_EQ(report.failed, 0u);
    const int* found = book.Find({1, 2});
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(*found, 12);
    EXPECT_EQ(book.QueuedCount(), 0u);
    EXPECT_EQ(book.LateBuildTotal(), 0u);
}

TEST_F(PipelineRequestTest, DuplicateRequestsBuildOnce)
{
    FakeBook book;
    EXPECT_TRUE(book.Request({1, 1}, "a") == FakeBook::RequestResult::QUEUED);
    EXPECT_TRUE(book.Request({1, 1}, "a") == FakeBook::RequestResult::ALREADY_QUEUED);
    EXPECT_TRUE(book.Request({1, 2}, "b") == FakeBook::RequestResult::QUEUED);
    book.Flush(Builder());
    EXPECT_EQ(buildCalls, 2);

    // 作成済みの鍵は、次のフレームで要求し直しても作らない。
    EXPECT_TRUE(book.Request({1, 1}, "a") == FakeBook::RequestResult::ALREADY_READY);
    const auto report = book.Flush(Builder());
    EXPECT_EQ(report.built, 0u);
    EXPECT_EQ(buildCalls, 2);
}

TEST_F(PipelineRequestTest, FailedBuildIsLoggedOnceAndNotRetried)
{
    FakeBook book;
    failShader = 7;
    book.Request({7, 1}, "bad");
    const auto first = book.Flush(Builder());
    EXPECT_EQ(first.failed, 1u);
    EXPECT_EQ(book.Find({7, 1}), nullptr);
    EXPECT_EQ(book.FailedCount(), 1u);

    // 失敗した鍵は再要求しても再試行しない (毎フレームのコンパイル待ちとログを避ける)。
    EXPECT_TRUE(book.Request({7, 1}, "bad") == FakeBook::RequestResult::KNOWN_FAILURE);
    book.Flush(Builder());
    EXPECT_EQ(buildCalls, 1);

    // Clear (シェーダー再読み込み) で失敗の記録も捨てるので、直したシェーダーは作り直せる。
    book.Clear();
    failShader = -1;
    EXPECT_TRUE(book.Request({7, 1}, "fixed") == FakeBook::RequestResult::QUEUED);
}

TEST_F(PipelineRequestTest, BuildNowDuringExecuteIsCountedPerPass)
{
    FakeBook book;
    book.Request({1, 1}, "prepared");
    book.Flush(Builder());

    // 準備済みの PSO を探すだけなら遅延作成に数えない。
    const auto prepared = book.FindOrBuildNow({1, 1}, "prepared", Builder(), "ForwardOpaque");
    EXPECT_NE(prepared.pipeline, nullptr);
    EXPECT_FALSE(prepared.built);
    EXPECT_EQ(book.LateBuildTotal(), 0u);

    // 準備に無い PSO を Execute 中に作ると、パス名別に数える。
    const auto late = book.FindOrBuildNow({2, 1}, "late", Builder(), "Bloom");
    EXPECT_NE(late.pipeline, nullptr);
    EXPECT_TRUE(late.built);
    EXPECT_TRUE(late.firstLateBuildForLabel);
    const auto lateAgain = book.FindOrBuildNow({2, 2}, "late", Builder(), "Bloom");
    EXPECT_FALSE(lateAgain.firstLateBuildForLabel);
    EXPECT_EQ(book.LateBuildTotal(), 2u);
    ASSERT_EQ(book.LateBuildByLabel().count("Bloom"), 1u);
    EXPECT_EQ(book.LateBuildByLabel().at("Bloom"), 2u);
    EXPECT_EQ(book.LateBuildByLabel().count("ForwardOpaque"), 0u);

    // 作った PSO は次の探索で見つかり、再作成されない。
    const int calls = buildCalls;
    EXPECT_NE(book.Find({2, 1}), nullptr);
    EXPECT_EQ(buildCalls, calls);

    book.ResetLateBuildStats();
    EXPECT_EQ(book.LateBuildTotal(), 0u);
}

TEST_F(PipelineRequestTest, RequestFlushedBeforeExecuteIsNotCountedAsLate)
{
    FakeBook book;
    // 準備段階で要求した PSO を、Flush 後の Execute が探すだけなら遅延作成は 0 のまま。
    book.Request({3, 1}, "geometry");
    book.Request({3, 2}, "geometry");
    book.Flush(Builder());
    EXPECT_NE(book.FindOrBuildNow({3, 1}, "geometry", Builder(), "DeferredGBuffer").pipeline, nullptr);
    EXPECT_NE(book.FindOrBuildNow({3, 2}, "geometry", Builder(), "DeferredGBuffer").pipeline, nullptr);
    EXPECT_EQ(book.LateBuildTotal(), 0u);
    EXPECT_TRUE(book.LateBuildByLabel().empty());
}

TEST_F(PipelineRequestTest, SinkRemovesDuplicatesAndKeepsOrder)
{
    PipelineRequestSink sink;
    PipelineRequest a;
    a.shader = {1, 1, 0};
    a.pipelineState = {2, 1, 0};
    PipelineRequest b = a;
    b.target = {5, 1, 0};
    PipelineRequest invalid;

    EXPECT_TRUE(sink.Add(a));
    EXPECT_FALSE(sink.Add(a));
    EXPECT_TRUE(sink.Add(b));
    // シェーダーまたは PSO 記述が無い要求は受け付けない。
    EXPECT_FALSE(sink.Add(invalid));
    ASSERT_EQ(sink.Requests().size(), 2u);
    EXPECT_EQ(sink.Requests()[0], a);
    EXPECT_EQ(sink.Requests()[1], b);

    sink.Clear();
    EXPECT_TRUE(sink.Requests().empty());
    EXPECT_TRUE(sink.Add(a));
}

} // namespace
} // namespace fbzz::tests
