/// @file    RenderGraphPackingTests.cpp
/// @brief   一時資源のヒープ配置 (PackTransientItems) が、寿命の重ならない資源どうしで領域を共有し、重なる資源とは分けることを固定する。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note GPU を使わない純粋な計算のテスト。置き場所の数値そのものを固定するので、貪欲法の規則 (大きい順・最も低い位置) が変わると落ちる。
#include <TestKit/TestKit.hpp>

#include <Graphics/Frame/RenderGraph/RenderGraphPacking.hpp>

#include <vector>

namespace fbzz::tests {
namespace {

using renderer::PackTransientItems;
using renderer::TransientPackItem;
using renderer::TransientPackResult;
using renderer::VerifyTransientPacking;

constexpr uint64_t UNIT = renderer::PLACEMENT_ALIGNMENT_DEFAULT;

TransientPackItem Item(int first, int last, uint64_t units, bool exclusive = false, uint32_t heapClass = 0)
{
    TransientPackItem item;
    item.firstPass = first;
    item.lastPass = last;
    item.sizeBytes = units * UNIT;
    item.exclusive = exclusive;
    item.heapClass = heapClass;
    return item;
}

} // namespace

class RenderGraphPackingTest : public testkit::Fixture {};

/// @brief 寿命が重なる 2 資源は領域を分け、ヒープはその合計になる。
TEST_F(RenderGraphPackingTest, SeparatesResourcesAliveAtTheSameTime)
{
    const std::vector<TransientPackItem> items{Item(0, 2, 4), Item(1, 3, 2)};
    const TransientPackResult result = PackTransientItems(items);
    ASSERT_EQ(result.heaps.size(), 1u);
    EXPECT_EQ(result.placements[0].offset, 0u);
    EXPECT_EQ(result.placements[1].offset, 4 * UNIT);
    EXPECT_EQ(result.heaps[0].sizeBytes, 6 * UNIT);
    EXPECT_FALSE(result.placements[0].sharesMemory);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 寿命が重ならなければ、大きさが違っても同じ先頭を使う。
TEST_F(RenderGraphPackingTest, SharesTheLowestOffsetBetweenDisjointLifetimesOfDifferentSizes)
{
    const std::vector<TransientPackItem> items{Item(0, 1, 8), Item(2, 3, 3), Item(4, 5, 5)};
    const TransientPackResult result = PackTransientItems(items);
    EXPECT_EQ(result.placements[0].offset, 0u);
    EXPECT_EQ(result.placements[1].offset, 0u);
    EXPECT_EQ(result.placements[2].offset, 0u);
    EXPECT_EQ(result.heaps[0].sizeBytes, 8 * UNIT);
    EXPECT_EQ(result.heaps[0].liveLowerBoundBytes, 8 * UNIT);
    EXPECT_TRUE(result.placements[1].sharesMemory);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 大きい資源を先に置くので、小さい資源が大きい資源の隙間を埋める。
TEST_F(RenderGraphPackingTest, PlacesLargestFirstAndFillsGaps)
{
    // 大 (0-1) と大 (2-3) の間に、中 (1-2) が両方と重なる。小 (0-0) は大 (2-3) の領域に入れる。
    const std::vector<TransientPackItem> items{Item(0, 1, 6), Item(2, 3, 6), Item(1, 2, 2), Item(0, 0, 1)};
    const TransientPackResult result = PackTransientItems(items);
    EXPECT_EQ(result.placements[0].offset, 0u);
    EXPECT_EQ(result.placements[1].offset, 0u);
    EXPECT_EQ(result.placements[2].offset, 6 * UNIT);
    // 小 (0-0) は大 (0-1) と重なるので 0 には置けず、中 (1-2) とは寿命が重ならないので、中と同じ 6 * UNIT に置く。
    EXPECT_EQ(result.placements[3].offset, 6 * UNIT);
    EXPECT_EQ(result.heaps[0].sizeBytes, 8 * UNIT);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 専用位置の資源は、寿命が重ならない資源とも領域を共有しない。
TEST_F(RenderGraphPackingTest, ExclusiveResourcesNeverShare)
{
    const std::vector<TransientPackItem> items{Item(0, 0, 4, true), Item(5, 5, 4)};
    const TransientPackResult result = PackTransientItems(items);
    EXPECT_NE(result.placements[0].offset, result.placements[1].offset);
    EXPECT_FALSE(result.placements[0].sharesMemory);
    EXPECT_FALSE(result.placements[1].sharesMemory);
    EXPECT_EQ(result.heaps[0].sizeBytes, 8 * UNIT);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 位置は資源ごとの単位 (MSAA は 4 MiB) の倍数になる。
TEST_F(RenderGraphPackingTest, AlignsOffsetsToEachResourceAlignment)
{
    TransientPackItem small = Item(0, 1, 1);
    TransientPackItem msaa = Item(0, 1, 1);
    msaa.sizeBytes = 2 * UNIT;
    msaa.alignment = renderer::PLACEMENT_ALIGNMENT_MSAA;
    // 大きい順に置くので msaa が先 (0)、small はその後ろ。msaa を小さい方にしても単位の倍数に揃う。
    const std::vector<TransientPackItem> items{small, msaa};
    const TransientPackResult result = PackTransientItems(items);
    EXPECT_EQ(result.placements[1].offset % renderer::PLACEMENT_ALIGNMENT_MSAA, 0u);
    EXPECT_EQ(result.placements[0].offset % UNIT, 0u);

    // msaa が後から置かれる順 (small の方が大きい) では 4 MiB へ繰り上がる。
    TransientPackItem big = Item(0, 1, 3);
    const std::vector<TransientPackItem> items2{big, msaa};
    const TransientPackResult result2 = PackTransientItems(items2);
    EXPECT_EQ(result2.placements[0].offset, 0u);
    EXPECT_EQ(result2.placements[1].offset, renderer::PLACEMENT_ALIGNMENT_MSAA);
    EXPECT_TRUE(VerifyTransientPacking(items2, result2));
}

/// @brief ヒープの種類が違う資源は別のヒープへ置く。
TEST_F(RenderGraphPackingTest, SplitsHeapsByHeapClass)
{
    const std::vector<TransientPackItem> items{Item(0, 1, 4, false, 2), Item(2, 3, 4, false, 1), Item(2, 3, 2, false, 2)};
    const TransientPackResult result = PackTransientItems(items);
    ASSERT_EQ(result.heaps.size(), 2u);
    EXPECT_EQ(result.heaps[0].heapClass, 1u);
    EXPECT_EQ(result.heaps[1].heapClass, 2u);
    EXPECT_EQ(result.placements[1].heap, 0u);
    EXPECT_EQ(result.placements[0].heap, 1u);
    // 種類 2 のヒープでは、寿命が重ならない 2 資源が先頭を共有する。
    EXPECT_EQ(result.placements[0].offset, 0u);
    EXPECT_EQ(result.placements[2].offset, 0u);
    EXPECT_EQ(result.heaps[1].sizeBytes, 4 * UNIT);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 同じ入力からは必ず同じ配置になる。
TEST_F(RenderGraphPackingTest, IsDeterministic)
{
    const std::vector<TransientPackItem> items{Item(0, 3, 5), Item(1, 2, 5), Item(2, 4, 5), Item(4, 6, 5), Item(0, 0, 1)};
    const TransientPackResult first = PackTransientItems(items);
    const TransientPackResult second = PackTransientItems(items);
    ASSERT_EQ(first.placements.size(), second.placements.size());
    for (size_t index = 0; index < first.placements.size(); ++index) {
        EXPECT_EQ(first.placements[index].offset, second.placements[index].offset);
        EXPECT_EQ(first.placements[index].heap, second.placements[index].heap);
    }
}

/// @brief 検査関数は、寿命が重なる 2 資源が同じ領域を使う配置を弾く。
TEST_F(RenderGraphPackingTest, VerificationRejectsOverlappingPlacements)
{
    const std::vector<TransientPackItem> items{Item(0, 2, 4), Item(1, 3, 4)};
    TransientPackResult result = PackTransientItems(items);
    ASSERT_TRUE(VerifyTransientPacking(items, result));
    result.placements[1].offset = 2 * UNIT;
    EXPECT_FALSE(VerifyTransientPacking(items, result));
    result.placements[1].offset = 4 * UNIT + 1;
    EXPECT_FALSE(VerifyTransientPacking(items, result));
}

/// @brief 同時に生きている量の下限と、実際のヒープの大きさの関係を、計測で見た形 (段階的に増減する資源) で固定する。
TEST_F(RenderGraphPackingTest, HeapSizeEqualsLiveLowerBoundForAChainOfResources)
{
    // 連鎖 A(0-1) → B(1-2) → C(2-3) → D(3-4)。同時に生きるのは隣どうしだけ。
    const std::vector<TransientPackItem> items{Item(0, 1, 4), Item(1, 2, 3), Item(2, 3, 4), Item(3, 4, 2)};
    const TransientPackResult result = PackTransientItems(items);
    EXPECT_EQ(result.heaps[0].liveLowerBoundBytes, 7 * UNIT);
    // A と C は同じ先頭 (0)、B と D はその直後 (4) に置かれ、ヒープの大きさは下限と一致する。
    EXPECT_EQ(result.heaps[0].sizeBytes, 7 * UNIT);
    EXPECT_EQ(result.heaps[0].sizeBytes, result.heaps[0].liveLowerBoundBytes);
    EXPECT_TRUE(VerifyTransientPacking(items, result));
}

/// @brief 実デバイスの問い合わせが無いときの見積もりは、64 KiB の倍数に切り上がる。
TEST_F(RenderGraphPackingTest, EstimateRoundsPlanesUpToTheAlignment)
{
    renderer::RenderGraphResourceDesc desc;
    desc.kind = renderer::RenderGraphResourceKind::Texture;
    desc.width = 100;
    desc.height = 100;
    desc.format = renderer::Format::R8;
    const renderer::RenderGraphAllocationInfo info = renderer::EstimateAllocation(desc);
    EXPECT_EQ(info.sizeBytes, UNIT);
    EXPECT_EQ(info.alignment, UNIT);
}

} // namespace fbzz::tests
