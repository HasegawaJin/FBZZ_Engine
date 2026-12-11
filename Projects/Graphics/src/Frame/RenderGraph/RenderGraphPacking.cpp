/// @file    RenderGraphPacking.cpp
/// @brief   一時資源の寿命の区間から、ヒープ上の位置を決める純粋な計算 (貪欲法) と、その検査・大きさの見積もり。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <Graphics/Frame/RenderGraph/RenderGraphPacking.hpp>

#include <Graphics/RHI/Resources/Format.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <utility>

namespace fbzz::renderer {
namespace {

/// 2 つの資源が同じパスのどこかで同時に生きているか。専用の位置を求める資源は、誰とでも同時に生きているものとして扱う。
bool LivesTogether(const TransientPackItem& a, const TransientPackItem& b)
{
    if (a.exclusive || b.exclusive) {
        return true;
    }
    return a.firstPass <= b.lastPass && b.firstPass <= a.lastPass;
}

/// ヒープ上の半開区間 [begin, end)。
struct Range {
    uint64_t begin = 0; ///< 区間の先頭 [byte]。
    uint64_t end = 0; ///< 区間の末尾 (含まない) [byte]。
};

/// 2 つの区間が 1 バイトでも重なるか。
bool RangesOverlap(const Range& a, const Range& b)
{
    return a.begin < b.end && b.begin < a.end;
}

/// 位置の低い順に並べた使用中の区間を見て、size バイトが収まる最も低い位置 (alignment の倍数) を返す。
uint64_t FindLowestFit(const std::vector<Range>& busy, uint64_t size, uint64_t alignment)
{
    uint64_t cursor = 0;
    for (const Range& range : busy) {
        // 次の使用中の区間の手前に収まるなら、そこで決まり。
        if (range.begin >= AlignUpBytes(cursor, alignment) + size) {
            break;
        }
        cursor = (std::max)(cursor, range.end);
    }
    return AlignUpBytes(cursor, alignment);
}

/// 同時に生きている資源の大きさの合計の最大値。ヒープの種類ごとに数える。
uint64_t LiveLowerBound(const std::vector<TransientPackItem>& items, const std::vector<size_t>& members)
{
    std::map<int, int64_t> delta;
    for (const size_t index : members) {
        const TransientPackItem& item = items[index];
        delta[item.firstPass] += static_cast<int64_t>(item.sizeBytes);
        delta[item.lastPass + 1] -= static_cast<int64_t>(item.sizeBytes);
    }
    int64_t live = 0;
    int64_t peak = 0;
    for (const auto& [pass, change] : delta) {
        (void)pass;
        live += change;
        peak = (std::max)(peak, live);
    }
    return static_cast<uint64_t>(peak);
}

/// 大きい順 (同じなら使い始めの早い順、それも同じなら入力の順) に並べた添字を返す。
std::vector<size_t> OrderBySize(const std::vector<TransientPackItem>& items)
{
    std::vector<size_t> order(items.size());
    for (size_t index = 0; index < order.size(); ++index) {
        order[index] = index;
    }
    std::stable_sort(order.begin(), order.end(), [&items](size_t a, size_t b) {
        if (items[a].sizeBytes != items[b].sizeBytes) {
            return items[a].sizeBytes > items[b].sizeBytes;
        }
        return items[a].firstPass < items[b].firstPass;
    });
    return order;
}

/// 種類ごとのヒープを作り、各資源に heap の添字を割り当てる。種類は昇順。
void AssignHeaps(const std::vector<TransientPackItem>& items, TransientPackResult& result)
{
    std::map<uint32_t, uint32_t> heapOfClass;
    for (const auto& item : items) {
        heapOfClass.emplace(item.heapClass, 0u);
    }
    uint32_t next = 0;
    for (auto& [heapClass, heap] : heapOfClass) {
        heap = next++;
        RenderGraphHeapLayout layout;
        layout.heapClass = heapClass;
        result.heaps.push_back(layout);
    }
    for (size_t index = 0; index < items.size(); ++index) {
        result.placements[index].heap = heapOfClass[items[index].heapClass];
    }
}

/// 同じヒープに置いた資源のうち、この資源が使う領域と重なる資源を集める (寿命は問わない)。重なるなら領域を共有している。
bool OverlapsAnotherInSpace(const TransientPackResult& result, const std::vector<TransientPackItem>& items, size_t index)
{
    const TransientPackPlacement& mine = result.placements[index];
    const Range myRange{mine.offset, mine.offset + items[index].sizeBytes};
    for (size_t other = 0; other < items.size(); ++other) {
        const TransientPackPlacement& theirs = result.placements[other];
        if (other == index || theirs.heap != mine.heap) {
            continue;
        }
        if (RangesOverlap(myRange, Range{theirs.offset, theirs.offset + items[other].sizeBytes})) {
            return true;
        }
    }
    return false;
}

} // namespace

TransientPackResult PackTransientItems(const std::vector<TransientPackItem>& items)
{
    // 貪欲法: 大きい資源から順に、同じヒープで寿命が重なる配置済みの資源を避けた最も低い位置へ置く。
    TransientPackResult result;
    result.placements.assign(items.size(), TransientPackPlacement{});
    AssignHeaps(items, result);

    std::vector<size_t> placed;
    placed.reserve(items.size());
    for (const size_t index : OrderBySize(items)) {
        const TransientPackItem& item = items[index];
        // 寿命が重なる配置済みの資源が使っている区間を、位置の低い順に集める。
        std::vector<Range> busy;
        for (const size_t other : placed) {
            if (result.placements[other].heap == result.placements[index].heap && LivesTogether(item, items[other])) {
                busy.push_back({result.placements[other].offset, result.placements[other].offset + items[other].sizeBytes});
            }
        }
        std::sort(busy.begin(), busy.end(), [](const Range& a, const Range& b) { return a.begin < b.begin; });
        result.placements[index].offset = FindLowestFit(busy, item.sizeBytes, item.alignment);
        placed.push_back(index);
    }

    // ヒープの大きさ・資源の数・下限を、種類ごとに数える。領域を共有しているかも、全部置き終わってから決める。
    std::vector<std::vector<size_t>> members(result.heaps.size());
    for (size_t index = 0; index < items.size(); ++index) {
        const TransientPackPlacement& placement = result.placements[index];
        RenderGraphHeapLayout& heap = result.heaps[placement.heap];
        heap.sizeBytes = (std::max)(heap.sizeBytes, placement.offset + items[index].sizeBytes);
        ++heap.resourceCount;
        members[placement.heap].push_back(index);
        result.placements[index].sharesMemory = OverlapsAnotherInSpace(result, items, index);
    }
    for (size_t heap = 0; heap < result.heaps.size(); ++heap) {
        result.heaps[heap].liveLowerBoundBytes = LiveLowerBound(items, members[heap]);
    }
    return result;
}

bool VerifyTransientPacking(const std::vector<TransientPackItem>& items, const TransientPackResult& result)
{
    // 入力と結果の数が合い、各資源が単位の倍数の位置でヒープに収まり、寿命が重なる 2 つが領域を共有していないことを確かめる。
    if (result.placements.size() != items.size()) {
        return false;
    }
    for (size_t index = 0; index < items.size(); ++index) {
        const TransientPackPlacement& placement = result.placements[index];
        if (placement.heap >= result.heaps.size()) {
            return false;
        }
        const uint64_t unit = items[index].alignment == 0 ? 1 : items[index].alignment;
        if (placement.offset % unit != 0 || placement.offset + items[index].sizeBytes > result.heaps[placement.heap].sizeBytes) {
            return false;
        }
        for (size_t other = index + 1; other < items.size(); ++other) {
            const TransientPackPlacement& theirs = result.placements[other];
            const bool sameHeap = theirs.heap == placement.heap;
            const bool spaceOverlap = RangesOverlap({placement.offset, placement.offset + items[index].sizeBytes},
                                                    {theirs.offset, theirs.offset + items[other].sizeBytes});
            if (sameHeap && spaceOverlap && LivesTogether(items[index], items[other])) {
                return false;
            }
        }
    }
    return true;
}

RenderGraphAllocationInfo EstimateAllocation(const RenderGraphResourceDesc& desc)
{
    // 色と深度の各面を 64 KiB の倍数へ切り上げて足す。実デバイスの GetResourceAllocationInfo の代わりになる見積もり。
    constexpr uint32_t DEPTH_BYTES = 4;
    constexpr uint32_t DEPTH_STENCIL_BYTES = 8;
    RenderGraphAllocationInfo info;
    info.alignment = PLACEMENT_ALIGNMENT_DEFAULT;
    const uint64_t pixels = static_cast<uint64_t>(desc.width) * desc.height;
    switch (desc.kind) {
    case RenderGraphResourceKind::RenderTarget: {
        const uint64_t colorPlane = AlignUpBytes(pixels * BytesPerPixel(desc.format), info.alignment);
        info.sizeBytes = colorPlane * desc.colorCount;
        if (desc.withDepth) {
            info.sizeBytes += AlignUpBytes(pixels * (desc.withStencil ? DEPTH_STENCIL_BYTES : DEPTH_BYTES), info.alignment);
        }
        break;
    }
    case RenderGraphResourceKind::Texture:
        info.sizeBytes = AlignUpBytes(pixels * BytesPerPixel(desc.format), info.alignment);
        break;
    case RenderGraphResourceKind::Buffer:
        info.sizeBytes = AlignUpBytes(desc.byteSize, info.alignment);
        break;
    case RenderGraphResourceKind::AccelerationStructure:
    case RenderGraphResourceKind::Unknown:
        break;
    }
    return info;
}

} // namespace fbzz::renderer
