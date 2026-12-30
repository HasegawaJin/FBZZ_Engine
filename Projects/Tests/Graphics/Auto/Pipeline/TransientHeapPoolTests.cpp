/// @file    TransientHeapPoolTests.cpp
/// @brief   ビューをまたいで共有するヒープ (TransientHeapPool) の、最大の大きさ・作り直しの条件・返却を GPU なしで固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 偽の描画器 (ResourceTrackingRenderer) の m_heaps が、ヒープの作成と解放を記録する。
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/ResourceTrackingRenderer.hpp>
#include <Graphics/Frame/Resources/TransientHeapPool.hpp>
#include <Graphics/Frame/Resources/TransientResources.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <cstddef>
#include <cstdint>

namespace {

namespace r = fbzz::renderer;
namespace tk = fbzz::testkit;

constexpr uint64_t UNIT = 64ull * 1024ull; ///< 配置の単位 (64 KiB)。

/// @brief 共有ヒープ 1 つに描画先 "Color" を 1 つ置く計画を作る (RenderGraph の計画の結果の代わり)。
/// @param[in] width 描画先の幅 [px]。変えると配置の鍵が変わり、一時資源は置き直す。
/// @param[in] heapBytes 共有ヒープの必要量 [byte]。
/// @return 1 パスだけの計画。
r::RenderGraphExecutionReport MakeSharedHeapReport(uint32_t width, uint64_t heapBytes)
{
    r::RenderGraphExecutionReport report;
    report.executionOrder = {0};
    r::RenderGraphHeapLayout heap;
    heap.heapClass = static_cast<uint32_t>(r::ResourceHeapKind::ALL);
    heap.shared = true;
    heap.sizeBytes = heapBytes;
    heap.resourceCount = 1;
    report.heaps.push_back(heap);
    r::RenderGraphResourceLifetime lifetime;
    lifetime.name = "Color";
    lifetime.firstPass = 0;
    lifetime.lastPass = 0;
    lifetime.heapIndex = 0;
    lifetime.placedBytes = heapBytes;
    lifetime.desc.kind = r::RenderGraphResourceKind::RenderTarget;
    lifetime.desc.width = width;
    lifetime.desc.height = 64;
    lifetime.desc.format = r::Format::RGBA8;
    report.lifetimes.push_back(lifetime);
    return report;
}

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

TEST_F(TransientHeapPoolTest, SingleViewReplanRebuildsSharedHeapOnlyWhenItsSizeChanges)
{
    // ビューが 1 つだけのとき、再計画で申告者が一瞬 0 人になって共有ヒープが返されると、大きさが同じでも毎回作り直しになる。
    // 一時資源 (TransientResources) は再計画でも申告者の番号を持ち続け、作り直しは必要量の最大が変わったときだけにする。
    r::TransientResources transients;
    transients.Reconcile(resources, MakeSharedHeapReport(64, 4 * UNIT));
    transients.Realize(resources);
    ASSERT_EQ(device.m_heaps.size(), 1u) << "最初の計画で共有ヒープを 1 つ作る";
    ASSERT_TRUE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid());

    // 形が変わって置き直しても、必要量が同じなら共有ヒープは作り直さない。資源だけを置き直す。
    transients.Reconcile(resources, MakeSharedHeapReport(65, 4 * UNIT));
    transients.Realize(resources);
    EXPECT_EQ(device.m_heaps.size(), 1u) << "大きさの変わらない再計画で、共有ヒープを作り直した";
    EXPECT_EQ(AliveHeaps(), 1u);
    EXPECT_TRUE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid()) << "置き直した資源が束縛できる";

    // 必要量が変わったときだけ、1 回作り直す。前のヒープは返す。
    transients.Reconcile(resources, MakeSharedHeapReport(65, 6 * UNIT));
    transients.Realize(resources);
    EXPECT_EQ(device.m_heaps.size(), 2u) << "必要量が変わった再計画では、共有ヒープを 1 回だけ作り直す";
    EXPECT_EQ(AliveHeaps(), 1u);

    // 申告を取り下げると、最後の申告者なので共有ヒープも返す。
    transients.Release(resources);
    EXPECT_EQ(AliveHeaps(), 0u);
}

TEST_F(TransientHeapPoolTest, ResizeKeepsTheSharedClaimAndDestroyReturnsIt)
{
    // 解像度の変更 (ReleasePlacement) では実体だけを返し、共有ヒープの申告は持ち続ける。ビューの破棄 (Release) だけが申告を取り下げる。
    // 以前は解像度の変更でも申告を取り下げ、ビューが 1 つだけだと共有ヒープが返されて、必要量が同じでも作り直していた。
    r::TransientResources transients;
    transients.Reconcile(resources, MakeSharedHeapReport(64, 4 * UNIT));
    transients.Realize(resources);
    ASSERT_EQ(device.m_heaps.size(), 1u) << "最初の計画で共有ヒープを 1 つ作る";
    const auto* owned = resources.Lifetime().TryGetOwnedSystem<r::TransientHeapPool>();
    ASSERT_NE(owned, nullptr);

    // 解像度を変える: 実体は返すが、申告は残るので共有ヒープも残る。
    transients.ReleasePlacement(resources);
    EXPECT_FALSE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid()) << "解像度の変更で、古い大きさの実体は返す";
    EXPECT_EQ(owned->MemberCount(), 1u) << "解像度の変更では申告を取り下げない";
    EXPECT_EQ(AliveHeaps(), 1u) << "申告者が残るので、共有ヒープは返さない";

    // 新しい解像度の計画 (必要量は同じ) を受け取り、元の解像度へ戻す。どちらでも共有ヒープは作り直さない。
    transients.Reconcile(resources, MakeSharedHeapReport(65, 4 * UNIT));
    transients.Realize(resources);
    EXPECT_TRUE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid()) << "新しい大きさの実体を共有ヒープへ置き直す";
    transients.ReleasePlacement(resources);
    transients.Reconcile(resources, MakeSharedHeapReport(64, 4 * UNIT));
    transients.Realize(resources);
    EXPECT_EQ(device.m_heaps.size(), 1u) << "解像度を変えて戻しても、必要量が同じなら共有ヒープを作り直さない";
    EXPECT_EQ(AliveHeaps(), 1u);
    EXPECT_TRUE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid());

    // ビューを破棄する: 申告を取り下げ、最後の申告者なので共有ヒープも返す。
    transients.Release(resources);
    EXPECT_EQ(owned->MemberCount(), 0u) << "ビューの破棄では申告を取り下げる";
    EXPECT_EQ(AliveHeaps(), 0u) << "最後の申告者が去ったので、共有ヒープを返す";
    EXPECT_FALSE(transients.FindTarget(r::GraphTargetId{"Color"}).IsValid());
}

TEST_F(TransientHeapPoolTest, TransientResourcesCarryTheirLogicalName)
{
    // 描画グラフの一時資源はどれも同じ 1 行で作られるので、作った場所の名前では見分けられない。論理名を付ける。
    r::TransientResources transients;
    transients.Reconcile(resources, MakeSharedHeapReport(64, 4 * UNIT));
    transients.Realize(resources);
    const auto* target = resources.Get(transients.FindTarget(r::GraphTargetId{"Color"}));
    ASSERT_NE(target, nullptr);

    EXPECT_EQ(tk::ResourceTrackingRenderer::DebugName(*target), "Color");

    transients.Release(resources);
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
