/// @file    TransientHeapPoolTests.cpp
/// @brief   ビューをまたいで共有するヒープ (TransientHeapPool) の、最大の大きさ・作り直しの条件・返却を GPU なしで固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 偽の描画器 (ResourceTrackingRenderer) の m_heaps が、ヒープの作成と解放を記録する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Frame/Resources/TransientHeapPool.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cstddef>
#include <cstdint>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

constexpr uint64_t UNIT = 64ull * 1024ull; ///< 配置の単位 (64 KiB)。

class TransientHeapPoolTest : public ::testing::Test {
protected:
    TransientHeapPoolTest() : resources(device)
    {
        device.m_measureAllocations = true;
    }

    /// @brief 生きているヒープの数。
    size_t AliveHeaps() const
    {
        size_t count = 0;
        for (const auto& heap : device.m_heaps) {
            count += heap.alive ? 1 : 0;
        }
        return count;
    }

    tk::ResourceTrackingRenderer device; ///< 偽の描画器。
    r::ResourceManager resources; ///< 資源管理。
    r::TransientHeapPool pool; ///< 試験対象。
};

TEST_F(TransientHeapPoolTest, HeapIsTheMaximumOfAllRequestsAndRebuiltOnlyWhenItChanges)
{
    const uint64_t first = pool.Join();
    const uint64_t second = pool.Join();
    pool.Request(first, {{0, 10 * UNIT}});
    pool.Request(second, {{0, 6 * UNIT}});

    const auto lease = pool.Acquire(resources, 0);
    ASSERT_NE(lease.heap, nullptr);
    EXPECT_EQ(lease.heap->GetSizeBytes(), 10 * UNIT) << "大きさは申告の最大";
    EXPECT_EQ(AliveHeaps(), 1u) << "ビューが 2 つでも、ヒープは 1 つ";

    // 申告が変わらなければ、同じヒープと同じ epoch が返る。
    const auto again = pool.Acquire(resources, 0);
    EXPECT_EQ(again.heap, lease.heap);
    EXPECT_EQ(again.epoch, lease.epoch);

    // 最大を超える申告で、作り直す。前のヒープは返される。
    pool.Request(second, {{0, 14 * UNIT}});
    const auto grown = pool.Acquire(resources, 0);
    ASSERT_NE(grown.heap, nullptr);
    EXPECT_EQ(grown.heap->GetSizeBytes(), 14 * UNIT);
    EXPECT_NE(grown.epoch, lease.epoch) << "作り直すと epoch が変わり、置いた資源の持ち主が気づける";
    EXPECT_EQ(AliveHeaps(), 1u);

    // 最大の申告者が去ると、次の Acquire で縮む。
    pool.Leave(resources, second);
    const auto shrunk = pool.Acquire(resources, 0);
    ASSERT_NE(shrunk.heap, nullptr);
    EXPECT_EQ(shrunk.heap->GetSizeBytes(), 10 * UNIT);
    EXPECT_EQ(pool.MemberCount(), 1u);

    // 最後の申告者が去ると、ヒープも返す。
    pool.Leave(resources, first);
    EXPECT_EQ(AliveHeaps(), 0u);
    EXPECT_EQ(pool.HeapBytes(), 0u);
}

TEST_F(TransientHeapPoolTest, SmallerRequestFromAnotherViewDoesNotRebuild)
{
    const uint64_t large = pool.Join();
    pool.Request(large, {{0, 8 * UNIT}});
    const auto lease = pool.Acquire(resources, 0);
    const uint64_t small = pool.Join();
    pool.Request(small, {{0, 3 * UNIT}});
    const auto after = pool.Acquire(resources, 0);
    EXPECT_EQ(after.epoch, lease.epoch) << "最大が変わらない申告では、作り直さない";
    EXPECT_EQ(device.m_heaps.size(), 1u);
}

TEST_F(TransientHeapPoolTest, ReleaseResourcesReturnsHeapsAndNextAcquireRebuildsWithNewEpoch)
{
    const uint64_t member = pool.Join();
    pool.Request(member, {{0, 4 * UNIT}});
    const auto lease = pool.Acquire(resources, 0);
    pool.ReleaseResources(resources);
    EXPECT_EQ(AliveHeaps(), 0u);
    const auto rebuilt = pool.Acquire(resources, 0);
    ASSERT_NE(rebuilt.heap, nullptr);
    EXPECT_NE(rebuilt.epoch, lease.epoch);
    EXPECT_EQ(AliveHeaps(), 1u);
}

TEST_F(TransientHeapPoolTest, HeapsAreKeptPerClass)
{
    const uint64_t member = pool.Join();
    pool.Request(member, {{1, 4 * UNIT}, {2, 2 * UNIT}});
    const auto rtDs = pool.Acquire(resources, 1);
    const auto textures = pool.Acquire(resources, 2);
    ASSERT_NE(rtDs.heap, nullptr);
    ASSERT_NE(textures.heap, nullptr);
    EXPECT_EQ(rtDs.heap->GetSizeBytes(), 4 * UNIT);
    EXPECT_EQ(textures.heap->GetSizeBytes(), 2 * UNIT);
    EXPECT_EQ(pool.HeapBytes(), 6 * UNIT);
}

} // namespace
