/// @file    FrameTimeSummaryTests.cpp
/// @brief   フレーム時間の内訳が、入れ子の区間とワーカーの時間を二度数えないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <TestKit/TestKit.hpp>
#include <Core/Profiler/FrameTimeSummary.hpp>
#include <numeric>
#include <string>
#include <utility>

namespace fbzz::tests {
namespace {

using profiler::FrameTimeCategory;
using profiler::PerformanceSnapshot;
using profiler::ProfileSampleKind;

/// @brief 計測結果を、開始した順に組み立てる。
class SnapshotBuilder {
public:
    /// @brief 区間を 1 つ足す。
    /// @param[in] name 区間名。
    /// @param[in] milliseconds 子を含む時間 [ms]。
    /// @param[in] parent 親の sampleId。0 は最上位。
    /// @param[in] kind 区間の計測か、外部で測った時間か。
    /// @return 足した区間の sampleId。
    uint64_t Add(std::string name, double milliseconds, uint64_t parent = 0, ProfileSampleKind kind = ProfileSampleKind::TIMED_SCOPE)
    {
        const uint64_t id = m_snapshot.samples.size() + FIRST_ID;
        profiler::PerformanceDescriptor descriptor;
        descriptor.sampleKey = id * 10;
        descriptor.name = std::move(name);
        m_snapshot.descriptors.push_back(std::move(descriptor));
        profiler::ProfileSample sample;
        sample.sampleId = id;
        sample.parentSampleId = parent;
        sample.sampleKey = id * 10;
        sample.inclusiveMs = milliseconds;
        sample.sampleKind = kind;
        m_snapshot.samples.push_back(sample);
        return id;
    }
    const PerformanceSnapshot& Snapshot() const { return m_snapshot; }

private:
    static constexpr uint64_t FIRST_ID = 501; ///< 最初の sampleId。フレームをまたいで増え続けるので、1 から始まるとは限らない。
    PerformanceSnapshot m_snapshot; ///< 組み立て中の計測結果。
};

/// @brief 分類の合計が、全体の合計と一致することを確かめる。
void ExpectCategoriesAddUpToTotal(const profiler::FrameTimeSummary& summary)
{
    const double sum = std::accumulate(summary.categoryMs.begin(), summary.categoryMs.end(), 0.0);
    EXPECT_NEAR(sum, summary.totalMs, 1.0e-9);
}

/// @brief 入れ子の区間は親の時間に含まれるので、合計にも分類にも一度だけ入る。
TEST(FrameTimeSummaryTest, CountsNestedScopesOnce)
{
    SnapshotBuilder builder;
    const auto render = builder.Add("RenderSystem", 10.0);
    const auto extract = builder.Add("RenderSystem::ExtractRenderScene", 6.0, render);
    builder.Add("RenderSceneExtractor::Materials", 4.0, extract);
    builder.Add("PhysicsSystem", 3.0);

    const auto summary = profiler::SummarizeFrameTime(builder.Snapshot());
    EXPECT_DOUBLE_EQ(summary.totalMs, 13.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::RENDER), 10.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::PHYSICS), 3.0);
    ExpectCategoriesAddUpToTotal(summary);
}

/// @brief 分類できない区間の中に分類できる区間があれば、その分だけを移す。
TEST(FrameTimeSummaryTest, MovesTheClassifiedPartOutOfAnUnclassifiedParent)
{
    SnapshotBuilder builder;
    const auto runtime = builder.Add("ProjectRuntime::Update", 10.0);
    builder.Add("ScriptSystem", 2.0, runtime);
    const auto physics = builder.Add("PhysicsSystem", 5.0, runtime);
    // 名前に Transform を含むが、物理の処理の一部なので物理に入れる。
    builder.Add("PhysicsSystem::WriteBackTransforms", 1.0, physics);

    const auto summary = profiler::SummarizeFrameTime(builder.Snapshot());
    EXPECT_DOUBLE_EQ(summary.totalMs, 10.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::SCENE), 2.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::PHYSICS), 5.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::OTHER), 3.0);
    ExpectCategoriesAddUpToTotal(summary);
}

/// @brief ワーカーで測った時間は足さず、メインスレッドが完了を待った時間だけを足す。
TEST(FrameTimeSummaryTest, LeavesOutTimeMeasuredOnWorkers)
{
    SnapshotBuilder builder;
    const auto render = builder.Add("RenderSystem", 4.0);
    builder.Add("RenderSceneExtractor::Instances::Material", 9.0, render, ProfileSampleKind::EXTERNAL_DURATION);
    builder.Add("AnimatorSystem", 7.0, 0, ProfileSampleKind::EXTERNAL_DURATION);
    builder.Add("Scheduler queue wait", 6.0, 0, ProfileSampleKind::EXTERNAL_DURATION);
    builder.Add("Scheduler main wait", 2.0, 0, ProfileSampleKind::EXTERNAL_DURATION);

    const auto summary = profiler::SummarizeFrameTime(builder.Snapshot());
    EXPECT_DOUBLE_EQ(summary.totalMs, 6.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::RENDER), 4.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::OTHER), 2.0);
    ExpectCategoriesAddUpToTotal(summary);
}

/// @brief 計測の誤差で子の合計が親を超えても、負の時間を出さない。
TEST(FrameTimeSummaryTest, NeverReportsNegativeTime)
{
    SnapshotBuilder builder;
    const auto runtime = builder.Add("ProjectRuntime::Update", 1.0);
    builder.Add("PhysicsSystem", 1.25, runtime);

    const auto summary = profiler::SummarizeFrameTime(builder.Snapshot());
    EXPECT_DOUBLE_EQ(summary.totalMs, 1.0);
    EXPECT_DOUBLE_EQ(summary.Of(FrameTimeCategory::OTHER), 0.0);
}

/// @brief 計測結果が無いフレームは、すべて 0 になる。
TEST(FrameTimeSummaryTest, ReturnsZeroWithoutSamples)
{
    const auto summary = profiler::SummarizeFrameTime({});
    EXPECT_DOUBLE_EQ(summary.totalMs, 0.0);
    ExpectCategoriesAddUpToTotal(summary);
}

} // namespace
} // namespace fbzz::tests
