/// @file    AssetImportQueueTests.cpp
/// @brief   再インポート猶予キューの順序・静止時間と、自動取り込み除外名の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Import/Queue/AssetImportQueue.hpp>
#include <TestKit/TestKit.hpp>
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

} // namespace fbzz::tests
