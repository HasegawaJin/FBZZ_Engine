/// @file    AssetPreviewPolicyTests.cpp
/// @brief   サムネイルの再試行ポリシー・LRU アクセス記録・読み込みパス変換の純粋な契約。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Panels/AssetBrowser/AssetPreviewAccessLog.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewPaths.hpp>
#include <Editor/Panels/AssetBrowser/AssetPreviewRetryPolicy.hpp>
#include <TestKit/TestKit.hpp>
#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::tests {

using namespace editor::assetthumbnail;

/// @brief 失敗していなければ、時刻に関係なく生成を試せる。
TEST(AssetPreviewRetryPolicyTest, NotFailedAlwaysMayAttempt)
{
    const PreviewRetry retry{};
    EXPECT_TRUE(CanRetryPreview(false, retry, 0.0));
}

/// @brief 失敗直後は待機し、間隔を過ぎると再試行できる。
TEST(AssetPreviewRetryPolicyTest, WaitsForIntervalAfterFailure)
{
    bool failed = false;
    PreviewRetry retry{};
    RecordPreviewFailure(failed, retry, 10.0);
    EXPECT_TRUE(failed);
    EXPECT_EQ(retry.count, 1u);
    EXPECT_FALSE(CanRetryPreview(failed, retry, 10.0 + PREVIEW_RETRY_INTERVAL_SECONDS * 0.5));
    EXPECT_TRUE(CanRetryPreview(failed, retry, 10.0 + PREVIEW_RETRY_INTERVAL_SECONDS));
}

/// @brief 失敗が上限回数に達すると、時間が経っても再試行しない。
TEST(AssetPreviewRetryPolicyTest, GivesUpAfterMaxRetries)
{
    bool failed = false;
    PreviewRetry retry{};
    double now = 0.0;
    for (uint32_t i = 0; i < PREVIEW_MAX_RETRIES; ++i) {
        RecordPreviewFailure(failed, retry, now);
        now += PREVIEW_RETRY_INTERVAL_SECONDS;
    }
    EXPECT_EQ(retry.count, PREVIEW_MAX_RETRIES);
    EXPECT_FALSE(CanRetryPreview(failed, retry, now + 1000.0));
}

/// @brief 成功すると失敗状態と回数が初期化される。
TEST(AssetPreviewRetryPolicyTest, SuccessClearsFailureState)
{
    bool failed = false;
    PreviewRetry retry{};
    RecordPreviewFailure(failed, retry, 1.0);
    RecordPreviewSuccess(failed, retry);
    EXPECT_FALSE(failed);
    EXPECT_EQ(retry.count, 0u);
    EXPECT_EQ(retry.nextTime, 0.0);
}

/// @brief 容量に達していなければ追い出さない。
TEST(AssetPreviewAccessLogTest, NoEvictionBelowCapacity)
{
    AssetPreviewAccessLog log;
    EXPECT_FALSE(log.Touch("a", 2).has_value());
    EXPECT_FALSE(log.Touch("b", 2).has_value());
    EXPECT_EQ(log.Size(), 2u);
}

/// @brief 容量を超えると、最後の使用が最も古いキーを追い出す。
TEST(AssetPreviewAccessLogTest, EvictsLeastRecentlyUsed)
{
    AssetPreviewAccessLog log;
    (void)log.Touch("a", 2);
    (void)log.Touch("b", 2);
    (void)log.Touch("a", 2);
    const auto evicted = log.Touch("c", 2);
    ASSERT_TRUE(evicted.has_value());
    EXPECT_EQ(*evicted, "b");
    EXPECT_TRUE(log.Contains("a"));
    EXPECT_TRUE(log.Contains("c"));
    EXPECT_FALSE(log.Contains("b"));
}

/// @brief 既にあるキーを触っても、容量いっぱいで追い出さない。
TEST(AssetPreviewAccessLogTest, TouchingExistingKeyDoesNotEvict)
{
    AssetPreviewAccessLog log;
    (void)log.Touch("a", 1);
    EXPECT_FALSE(log.Touch("a", 1).has_value());
    EXPECT_EQ(log.Size(), 1u);
}

/// @brief EraseIf は述語に合うキーだけを消し、消した数を返す。
TEST(AssetPreviewAccessLogTest, EraseIfRemovesMatchingKeys)
{
    AssetPreviewAccessLog log;
    (void)log.Touch("keep", 8);
    (void)log.Touch("drop1", 8);
    (void)log.Touch("drop2", 8);
    const size_t removed = log.EraseIf([](const std::string& key) { return key.starts_with("drop"); });
    EXPECT_EQ(removed, 2u);
    EXPECT_TRUE(log.Contains("keep"));
    log.Clear();
    EXPECT_EQ(log.Size(), 0u);
}

/// @brief 変更されたファイルは、そのファイル自身とサブアセット ("::" 付き) のキーに影響する。
TEST(AssetPreviewAccessLogTest, KeysAffectedBySourceIncludeSubAssets)
{
    AssetPreviewAccessLog log;
    (void)log.Touch("Assets/Foo.fbx", 8);
    (void)log.Touch("Assets/Foo.fbx::mesh0", 8);
    (void)log.Touch("Assets/Foo2.fbx", 8);
    std::vector<std::string> affected = log.KeysAffectedBy("Assets/Foo.fbx");
    std::sort(affected.begin(), affected.end());
    ASSERT_EQ(affected.size(), 2u);
    EXPECT_EQ(affected[0], "Assets/Foo.fbx");
    EXPECT_EQ(affected[1], "Assets/Foo.fbx::mesh0");
}

/// @brief Assets/ 相対のパスだけがプロジェクトルート配下の実パスへ変換される。
TEST(AssetPreviewPathsTest, ToTextureLoadPathResolvesAssetRelativePaths)
{
    EXPECT_EQ(ToTextureLoadPath("Assets/a.png", "C:/Proj"), "C:/Proj/Assets/a.png");
    EXPECT_EQ(ToTextureLoadPath("Assets\\a.png", "C:/Proj"), "C:/Proj/Assets/a.png");
    EXPECT_EQ(ToTextureLoadPath("D:/other/a.png", "C:/Proj"), "D:/other/a.png");
    EXPECT_EQ(ToTextureLoadPath("Assets/a.png", ""), "Assets/a.png");
}

} // namespace fbzz::tests
