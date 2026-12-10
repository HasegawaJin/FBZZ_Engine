/// @file    PipelineTableTests.cpp
/// @brief   PSO の表 (作成中・完成・失敗) と作成ワーカーを、GPU を使わずに検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-10
#include <TestKit/TestKit.hpp>
#include "RHI/State/PipelineCompileWorkers.hpp"
#include "RHI/State/PipelineTable.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {

/// @brief GPU を使わずに表を検証するための鍵。
struct FakeKey {
    int shader = 0; ///< シェーダーの識別子。
    int state = 0; ///< PSO 記述の識別子。
    bool operator==(const FakeKey&) const = default;
};

struct FakeKeyHash {
    size_t operator()(const FakeKey& key) const { return std::hash<int>{}(key.shader * 1000 + key.state); }
};

/// @brief 単項 & を取られると中身を捨てる保持型。WRL の ComPtr::operator& と同じ振る舞いを真似る。
/// @see https://learn.microsoft.com/en-us/cpp/cppcx/wrl/comptr-class#operator-ampersand ComPtr::operator&
struct ClearingHandle {
    int value = 0; ///< 保持している PSO の代わり。0 は空。
    ClearingHandle* operator&()
    {
        value = 0;
        return this;
    }
    const ClearingHandle* operator&() const { return this; }
};

using IntTable = renderer::PipelineTable<FakeKey, FakeKeyHash, int>;
using ClearingTable = renderer::PipelineTable<FakeKey, FakeKeyHash, ClearingHandle>;

class PipelineTableTest : public testkit::Fixture {};

TEST_F(PipelineTableTest, AcquireBuildsOnceAndReturnsTheSamePipeline)
{
    IntTable table;
    int builds = 0;
    const auto build = [&builds](int& out) {
        ++builds;
        out = 42;
        return true;
    };
    const auto first = table.Acquire({1, 1}, build);
    EXPECT_TRUE(first.ready);
    EXPECT_TRUE(first.builtHere);
    EXPECT_EQ(first.pipeline, 42);
    const auto second = table.Acquire({1, 1}, build);
    EXPECT_TRUE(second.ready);
    EXPECT_FALSE(second.builtHere);
    EXPECT_EQ(second.pipeline, 42);
    EXPECT_EQ(builds, 1);
}

TEST_F(PipelineTableTest, FailedBuildIsNotRetriedUntilClear)
{
    IntTable table;
    int builds = 0;
    const auto failing = [&builds](int&) {
        ++builds;
        return false;
    };
    EXPECT_FALSE(table.Acquire({2, 1}, failing).ready);
    EXPECT_FALSE(table.Acquire({2, 1}, failing).ready);
    EXPECT_EQ(builds, 1);
    EXPECT_FALSE(table.Reserve({2, 1}));

    // 記録を捨てれば作り直す (シェーダーの再読み込み後に直っていることがある)。
    table.Clear();
    EXPECT_FALSE(table.Acquire({2, 1}, failing).ready);
    EXPECT_EQ(builds, 2);
}

TEST_F(PipelineTableTest, AcquireWaitsForAReservedBuildInsteadOfBuildingAgain)
{
    IntTable table;
    ASSERT_TRUE(table.Reserve({3, 1}));
    EXPECT_FALSE(table.Reserve({3, 1}));
    EXPECT_EQ(table.BuildingCount(), 1u);

    // 別のスレッド (ワーカーの代わり) が少し遅れて作り終える。描画側は作らずに待って受け取る。
    std::thread worker([&table] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        table.Complete({3, 1}, true, 7);
    });
    bool builtByCaller = false;
    const auto result = table.Acquire({3, 1}, [&builtByCaller](int& out) {
        builtByCaller = true;
        out = -1;
        return true;
    });
    worker.join();
    EXPECT_TRUE(result.ready);
    EXPECT_TRUE(result.waited);
    EXPECT_FALSE(result.builtHere);
    EXPECT_FALSE(builtByCaller);
    EXPECT_EQ(result.pipeline, 7);
    EXPECT_EQ(table.BuildingCount(), 0u);
}

TEST_F(PipelineTableTest, PipelineWhoseAddressOfClearsItSurvivesStorageAndLookup)
{
    // ComPtr のように単項 & が中身を捨てる型でも、表は & を使わずに保持して値で返す。
    ClearingTable table;
    const auto build = [](ClearingHandle& out) {
        out.value = 41;
        return true;
    };
    const auto late = table.Acquire({4, 1}, build);
    ASSERT_TRUE(late.ready);
    EXPECT_EQ(late.pipeline.value, 41);
    const auto again = table.Acquire({4, 1}, build);
    ASSERT_TRUE(again.ready);
    EXPECT_EQ(again.pipeline.value, 41);

    ASSERT_TRUE(table.Reserve({4, 2}));
    ClearingHandle completed;
    completed.value = 52;
    table.Complete({4, 2}, true, completed);
    const auto reserved = table.Acquire({4, 2}, build);
    ASSERT_TRUE(reserved.ready);
    EXPECT_EQ(reserved.pipeline.value, 52);
}

TEST_F(PipelineTableTest, ClearWaitsForBuildsInProgress)
{
    IntTable table;
    ASSERT_TRUE(table.Reserve({5, 1}));
    std::atomic<bool> completed{false};
    std::thread worker([&table, &completed] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        completed = true;
        table.Complete({5, 1}, true, 1);
    });
    table.Clear();
    EXPECT_TRUE(completed.load());
    EXPECT_EQ(table.BuildingCount(), 0u);
    EXPECT_EQ(table.ReadyCount(), 0u);
    worker.join();
}

TEST_F(PipelineTableTest, WorkersRunEveryJobAndDrainOnStop)
{
    renderer::PipelineCompileWorkers workers;
    workers.Start(3);
    std::atomic<int> runs{0};
    for (int index = 0; index < 64; ++index) {
        workers.Enqueue([&runs] { ++runs; });
    }
    workers.Stop();
    EXPECT_EQ(runs.load(), 64);
}

TEST_F(PipelineTableTest, BackgroundJobsRunOnlyAfterUrgentJobs)
{
    // 記録から読んだ PSO (急がない列) が大量に積まれていても、描画の先回り (急ぐ列) が先に取られる。
    renderer::PipelineCompileWorkers workers;
    workers.Start(1);
    std::mutex orderMutex;
    std::vector<int> order;
    std::atomic<bool> release{false};
    std::atomic<bool> started{false};
    // 1 本しかないワーカーを塞ぎ、その間に両方の列へ積む。
    workers.Enqueue([&release, &started] {
        started = true;
        while (!release) {
            std::this_thread::yield();
        }
    });
    while (!started) {
        std::this_thread::yield();
    }
    const auto record = [&orderMutex, &order](int value) {
        std::lock_guard lock(orderMutex);
        order.push_back(value);
    };
    for (int index = 0; index < 8; ++index) {
        workers.EnqueueBackground([record, index] { record(100 + index); });
    }
    workers.Enqueue([record] { record(1); });
    workers.Enqueue([record] { record(2); });
    release = true;
    workers.Stop();

    ASSERT_EQ(order.size(), 10u);
    EXPECT_EQ(order[0], 1);
    EXPECT_EQ(order[1], 2);
    for (size_t index = 2; index < order.size(); ++index) {
        EXPECT_EQ(order[index], 100 + static_cast<int>(index) - 2);
    }
}

TEST_F(PipelineTableTest, WorkersWithoutThreadsRunJobsInline)
{
    renderer::PipelineCompileWorkers workers;
    int runs = 0;
    workers.Enqueue([&runs] { ++runs; });
    EXPECT_EQ(runs, 1);
    EXPECT_GE(renderer::PipelineCompileWorkers::DefaultThreadCount(), 1u);
    EXPECT_LE(renderer::PipelineCompileWorkers::DefaultThreadCount(), 4u);
}

TEST_F(PipelineTableTest, ReservedBuildsFromWorkersAreAcquiredOnce)
{
    // ワーカーが先回りで作った鍵は、描画側では作らずに引ける。
    IntTable table;
    renderer::PipelineCompileWorkers workers;
    workers.Start(2);
    std::atomic<int> builds{0};
    for (int shader = 1; shader <= 16; ++shader) {
        const FakeKey key{shader, 1};
        if (table.Reserve(key)) {
            workers.Enqueue([&table, &builds, key] {
                ++builds;
                table.Complete(key, true, key.shader * 10);
            });
        }
    }
    int builtByCaller = 0;
    for (int shader = 1; shader <= 16; ++shader) {
        const auto result = table.Acquire({shader, 1}, [&builtByCaller](int& out) {
            ++builtByCaller;
            out = 0;
            return true;
        });
        EXPECT_TRUE(result.ready);
        EXPECT_EQ(result.pipeline, shader * 10);
    }
    workers.Stop();
    EXPECT_EQ(builds.load(), 16);
    EXPECT_EQ(builtByCaller, 0);
}

} // namespace
} // namespace fbzz::tests
