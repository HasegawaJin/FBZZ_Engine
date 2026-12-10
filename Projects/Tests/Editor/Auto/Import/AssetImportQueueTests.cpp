/// @file    AssetImportQueueTests.cpp
/// @brief   再インポート猶予キューの順序・静止時間と、自動取り込み除外名の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <TestKit/TestKit.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <chrono>
#include <string>
#include <vector>

namespace fbzz::tests {

using editor::AssetImportQueue;
using Clock = std::chrono::steady_clock;

/// @brief 静止時間に満たない候補は取り出されず、控えに残る。
TEST(AssetImportQueueTest, HoldsCandidatesUntilQuietTimePasses)
{
    AssetImportQueue queue;
    const auto start = Clock::now();
    queue.ScheduleReimport("C:/p/a.fbx", start);
    EXPECT_TRUE(queue.TakeDueReimports(start + AssetImportQueue::QUIET_TIME / 2).empty());
    const auto due = queue.TakeDueReimports(start + AssetImportQueue::QUIET_TIME);
    ASSERT_EQ(due.size(), 1u);
    EXPECT_EQ(due[0], "C:/p/a.fbx");
}

/// @brief 取り出した候補は控えから外れ、2 回目は空になる。
TEST(AssetImportQueueTest, TakenCandidatesAreRemoved)
{
    AssetImportQueue queue;
    const auto start = Clock::now();
    queue.ScheduleReimport("C:/p/a.fbx", start);
    EXPECT_EQ(queue.TakeDueReimports(start + std::chrono::seconds(5)).size(), 1u);
    EXPECT_TRUE(queue.TakeDueReimports(start + std::chrono::seconds(10)).empty());
}

/// @brief 古い通知から順に、同じ時刻ならパスの辞書順で取り出される。
TEST(AssetImportQueueTest, OrdersByNotificationTimeThenPath)
{
    AssetImportQueue queue;
    const auto start = Clock::now();
    queue.ScheduleReimport("C:/p/b.fbx", start);
    queue.ScheduleReimport("C:/p/a.fbx", start);
    queue.ScheduleReimport("C:/p/old.fbx", start - std::chrono::milliseconds(100));
    const std::vector<std::string> due = queue.TakeDueReimports(start + std::chrono::seconds(5));
    ASSERT_EQ(due.size(), 3u);
    EXPECT_EQ(due[0], "C:/p/old.fbx");
    EXPECT_EQ(due[1], "C:/p/a.fbx");
    EXPECT_EQ(due[2], "C:/p/b.fbx");
}

/// @brief 同じ原本を再通知すると時刻が上書きされ、静止時間の数え直しになる。
TEST(AssetImportQueueTest, RepeatedNotificationRestartsQuietTime)
{
    AssetImportQueue queue;
    const auto start = Clock::now();
    queue.ScheduleReimport("C:/p/a.fbx", start);
    queue.ScheduleReimport("C:/p/a.fbx", start + AssetImportQueue::QUIET_TIME);
    EXPECT_TRUE(queue.TakeDueReimports(start + AssetImportQueue::QUIET_TIME + AssetImportQueue::QUIET_TIME / 2).empty());
    EXPECT_EQ(queue.TakeDueReimports(start + AssetImportQueue::QUIET_TIME * 2).size(), 1u);
}

/// @brief バックアップ等の接尾辞を持つ名前は大文字小文字を問わず自動取り込みから除外される。
TEST(AssetImportQueueTest, ExcludesBackupLikeNames)
{
    using editor::IsExcludedFromAutoImport;
    EXPECT_TRUE(IsExcludedFromAutoImport("C:/p/Assets/hero_backup.fbx"));
    EXPECT_TRUE(IsExcludedFromAutoImport("C:/p/Assets/hero_OLD.FBX"));
    EXPECT_TRUE(IsExcludedFromAutoImport("C:/p/Assets/hero_wip.png"));
    EXPECT_FALSE(IsExcludedFromAutoImport("C:/p/Assets/hero.fbx"));
    EXPECT_FALSE(IsExcludedFromAutoImport("C:/p/Assets/backup_hero.fbx"));
}

/// @brief バッチの実行中にキューを破棄しても、ワーカーが破棄済みのメンバーを触って落ちない。
/// @note ワーカーは this を捕捉して m_statusMutex などを触る。以前はデストラクターが待たず、破棄後にワーカーが解放済みのメモリを読み書きしていた。解放後の使用は毎回は表面化しないので、ここでは「破棄がワーカーの完了まで戻らない (落ちずに戻る)」ことを繰り返して確かめる。
TEST(AssetImportQueueTest, DestroyingTheQueueDuringABatchWaitsForTheWorker)
{
    if (fbzz::TaskSystem::WorkerCount() == 0) {
        fbzz::TaskSystem::Init(2);
    }
    for (int round = 0; round < 20; ++round) {
        AssetImportQueue queue;
        // 存在しない原本を 3 件積む。変換は失敗して速やかに終わるが、ワーカーは状況文字列と完了数を書く。
        for (int i = 0; i < 3; ++i) {
            queue.Enqueue("C:/__fbzz_missing__/model" + std::to_string(i) + ".fbx", editor::FbxImportOptions{});
        }
        queue.RequestStart();
        // Update がバッチを開始する (ワーカーを Submit する)。完了を待たずに、そのままスコープを抜けて破棄する。
        const editor::ImportBatchResult started = queue.Update();
        EXPECT_FALSE(started.finished);
    }
}

} // namespace fbzz::tests
