/// @file    TaskSystemConcurrencyTests.cpp
/// @brief   TaskSystem の複数タスク完了とワーカー数設定を自動検証する。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>

#include <Engine/Core/Concurrency/TaskSystem.hpp>

#include <atomic>
#include <chrono>
#include <exception>
#include <future>
#include <latch>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fbzz::tests {

class TaskSystemConcurrencyTest : public testkit::EngineFixture {};

/// @brief Uses the requested worker count.
TEST_F(TaskSystemConcurrencyTest, UsesTheRequestedWorkerCount)
{
    fbzz::TaskSystem::Init(1);
    EXPECT_EQ(fbzz::TaskSystem::WorkerCount(), 1);
    fbzz::TaskSystem::Shutdown();
}

/// @brief Completes all submitted tasks.
TEST_F(TaskSystemConcurrencyTest, CompletesAllSubmittedTasks)
{
    fbzz::TaskSystem::Init(2);
    constexpr int TASK_COUNT = 8;
    std::atomic<int> completed{ 0 };
    std::vector<std::future<void>> futures;
    futures.reserve(TASK_COUNT);

    for (int i = 0; i < TASK_COUNT; ++i) {
        futures.push_back(fbzz::TaskSystem::Submit([&completed] {
            completed.fetch_add(1, std::memory_order_relaxed);
        }));
    }
    for (auto& future : futures) {
        future.get();
    }

    EXPECT_EQ(completed.load(std::memory_order_relaxed), TASK_COUNT);
    fbzz::TaskSystem::Shutdown();
}

/// @brief Answers zero without a pool.
TEST_F(TaskSystemConcurrencyTest, AnswersZeroWithoutAPool)
{
    // 問い合わせは Init の前にも来る (起動途中のシステムが並列度を見る)。落ちずに 0 と答えること。
    fbzz::TaskSystem::Shutdown();

    EXPECT_EQ(fbzz::TaskSystem::WorkerCount(), 0);
    EXPECT_EQ(fbzz::TaskSystem::PendingCount(), 0);
}

/// @brief Has no pending tasks right after init.
TEST_F(TaskSystemConcurrencyTest, HasNoPendingTasksRightAfterInit)
{
    fbzz::TaskSystem::Init(2);

    EXPECT_EQ(fbzz::TaskSystem::PendingCount(), 0);

    fbzz::TaskSystem::Shutdown();
}

/// @brief Reports queued pool work and named external workers.
TEST_F(TaskSystemConcurrencyTest, ReportsQueuedPoolWorkAndNamedExternalWorkers)
{
    fbzz::TaskSystem::Init(1);
    std::latch started(1);
    std::latch release(1);
    auto active = fbzz::TaskSystem::Submit([&started, &release] {
        started.count_down();
        release.wait();
    });
    started.wait();
    auto queued = fbzz::TaskSystem::Submit([] {});

    const auto poolStats = fbzz::TaskSystem::GetStats();
    EXPECT_EQ(poolStats.workerCount, 1);
    EXPECT_EQ(poolStats.activeCount, 1);
    EXPECT_EQ(poolStats.queuedCount, 1);
    EXPECT_EQ(poolStats.externalWorkerCount, 0);
    {
        fbzz::TaskSystem::ExternalWorkerScope worker(fbzz::TaskSystem::ExternalWorkerCategory::VolumeFluid);
        const auto externalStats = fbzz::TaskSystem::GetStats();
        EXPECT_EQ(externalStats.externalWorkerCount, 1);
        EXPECT_EQ(externalStats.externalFluidWorkerCount, 1);
    }
    release.count_down();
    auto accountingBarrier = fbzz::TaskSystem::Submit([] {});
    active.get();
    queued.get();
    accountingBarrier.get();
    const auto measuredStats = fbzz::TaskSystem::GetStats();
    EXPECT_GE(measuredStats.completedCount, 2u);
    EXPECT_GT(measuredStats.totalQueueWaitMs, 0.0);
    EXPECT_GT(measuredStats.totalExecutionMs, 0.0);
    fbzz::TaskSystem::Shutdown();
}

/// @brief Survives Shutdown racing many Submit and GetStats callers.
TEST_F(TaskSystemConcurrencyTest, SurvivesShutdownRacingManySubmitters)
{
    // 以前は s_pool が同期なしの unique_ptr で、Shutdown が解放した直後のプールへ Submit / GetStats が触れて解放後使用になった。
    // 競合は決定的には起こせないので、多数のスレッドから投入と問い合わせを続けながら Shutdown する。
    // 修正後は、落ちないことと、Shutdown 後に投入された分も呼び出し元で実行されて future が必ず完了することを確かめる。
    fbzz::TaskSystem::Init(2);
    constexpr int SUBMITTER_COUNT = 6;
    std::atomic<bool> stopSubmitting{ false };
    std::atomic<int> executed{ 0 };
    std::atomic<int> submitted{ 0 };
    std::vector<std::thread> submitters;
    for (int i = 0; i < SUBMITTER_COUNT; ++i) {
        submitters.emplace_back([&] {
            while (!stopSubmitting.load(std::memory_order_relaxed)) {
                auto future = fbzz::TaskSystem::Submit([&executed] {
                    executed.fetch_add(1, std::memory_order_relaxed);
                });
                submitted.fetch_add(1, std::memory_order_relaxed);
                (void)fbzz::TaskSystem::GetStats();
                (void)fbzz::TaskSystem::WorkerCount();
                future.get();
            }
        });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    fbzz::TaskSystem::Shutdown();
    // Shutdown の後もしばらく投入を続けさせ、プールが無い状態の投入が落ちないことを見る。
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    stopSubmitting.store(true, std::memory_order_relaxed);
    for (auto& submitter : submitters) {
        submitter.join();
    }

    EXPECT_EQ(executed.load(), submitted.load());
    EXPECT_EQ(fbzz::TaskSystem::WorkerCount(), 0);
}

/// @brief Completes a task submitted from a running task while Shutdown drains.
TEST_F(TaskSystemConcurrencyTest, CompletesTaskSubmittedWhileShutdownDrains)
{
    // 以前は、Shutdown (デストラクター) が残りを消化している最中に、実行中のタスクが Submit した分が
    // 空になった s_pool を踏むか、全ワーカーが抜けた後のキューに残って future が完了しなかった。
    fbzz::TaskSystem::Init(1);
    std::latch started(1);
    std::latch release(1);
    std::future<int> nested;
    auto outer = fbzz::TaskSystem::Submit([&] {
        started.count_down();
        release.wait();
        nested = fbzz::TaskSystem::Submit([] { return 7; });
    });
    started.wait();

    std::thread shutdownThread([] { fbzz::TaskSystem::Shutdown(); });
    // Shutdown が停止要求を出すまで少し待つ (間に合わなくても結果は同じで、テストは通る)。
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    release.count_down();
    shutdownThread.join();

    outer.get();
    ASSERT_TRUE(nested.valid());
    ASSERT_EQ(nested.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_EQ(nested.get(), 7);
}

/// @brief Runs a task submitted after Shutdown on the calling thread.
TEST_F(TaskSystemConcurrencyTest, RunsTaskSubmittedAfterShutdownOnTheCaller)
{
    fbzz::TaskSystem::Init(1);
    fbzz::TaskSystem::Shutdown();

    const std::thread::id caller = std::this_thread::get_id();
    auto future = fbzz::TaskSystem::Submit([] { return std::this_thread::get_id(); });

    // プールが無いので積んでも誰も実行しない。呼び出し元で実行して future を完了させるのが約束。
    ASSERT_EQ(future.wait_for(std::chrono::seconds(0)), std::future_status::ready);
    EXPECT_EQ(future.get(), caller);
}

/// @brief Delivers a task exception through the future and keeps the pool alive.
TEST_F(TaskSystemConcurrencyTest, DeliversTaskExceptionThroughTheFutureAndKeepsThePoolAlive)
{
    // SubmitRaw へ直接渡した処理の例外はワーカーの最上位で捕まえる (private なので直接は試せない)。
    // ここでは公開の経路で、例外が future に預けられ、ワーカーが生きたまま次のタスクを実行できることを見る。
    fbzz::TaskSystem::Init(1);
    auto failing = fbzz::TaskSystem::Submit([] { std::rethrow_exception(std::make_exception_ptr(std::runtime_error("task failure"))); });
    EXPECT_THROW(failing.get(), std::runtime_error);

    auto next = fbzz::TaskSystem::Submit([] { return 3; });
    EXPECT_EQ(next.get(), 3);
    fbzz::TaskSystem::Shutdown();
}

} /// @note namespace fbzz::tests
