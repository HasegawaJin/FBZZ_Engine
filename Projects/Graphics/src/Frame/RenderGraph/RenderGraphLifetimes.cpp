/// @file    RenderGraphLifetimes.cpp
/// @brief   レンダーグラフの資源の寿命 (最初に書くパス〜最後に読むパス) の解析と、ヒープ上の置き場所 (オフセット) の決定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphPlanner.hpp>

#include <Graphics/Frame/RenderGraph/RenderBlackboard.hpp>
#include <Graphics/Frame/RenderGraph/RenderGraphPacking.hpp>

#include <algorithm>
#include <cassert>
#include <unordered_map>
#include <utility>

namespace fbzz::renderer {
namespace {

/// ヒープに置く資源か。外部 (取り込み) のもの・一時でないもの・グラフが所有しないもの・加速構造・形の分からないものは置かない。
bool IsPlaceable(const RenderGraphResourceDesc& desc)
{
    if (desc.external || !desc.transient || !desc.owned) {
        return false;
    }
    return desc.kind == RenderGraphResourceKind::RenderTarget || desc.kind == RenderGraphResourceKind::Texture ||
           desc.kind == RenderGraphResourceKind::Buffer;
}

} // namespace

bool RenderGraphPlanner::IsBlackboardName(const std::string& name)
{
    // リソース名がブラックボード (パス間で受け渡す小さな値の入れ物。依存解析のために "bb:" 付きの名前を持つ) のものかを名前の接頭辞で判定する。
    // ブラックボードは GPU のリソースではないので、寿命やメモリ共有の計算から除外するために使う。
    return name.starts_with(BLACKBOARD_RESOURCE_PREFIX);
}

std::vector<RenderGraphResourceLifetime> RenderGraphPlanner::CollectLifetimes(
    const RenderGraphDeclaration& declaration, const std::vector<size_t>& order)
{
    // 実行順が決まったあとに、各リソースが「何番目のパスから何番目のパスまで」使われるか (寿命) を求める。
    // 使い始めの早い順 (同じなら名前順) に並べて返す。この順に処理すれば、置き場所が毎回同じ結果になる。
    const auto infos = BuildPassInfos(declaration.Passes());
    const auto& resources = declaration.Resources();
    std::unordered_map<std::string, RenderGraphResourceLifetime> byName;
    for (size_t orderIndex = 0; orderIndex < order.size(); ++orderIndex) {
        const size_t passIndex = order[orderIndex];
        const PassInfo& info = infos[passIndex];
        // リソースを「このパスで使った」と記録する。初めてなら開始位置を、毎回終了位置を更新する。
        // 初めて触るパスが「読むだけ」なら、中身が未初期化のものを読む疑いとして覚える。
        auto touch = [&](const std::string& name, bool readsOnly) {
            if (IsBlackboardName(name)) {
                return;
            }
            auto& lt = byName[name];
            lt.name = name;
            if (lt.firstPass < 0) {
                lt.firstPass = static_cast<int>(orderIndex);
                lt.firstTouchReads = readsOnly;
            }
            lt.lastPass = static_cast<int>(orderIndex);
            if (auto desc = resources.find(name); desc != resources.end()) {
                lt.desc = desc->second;
            }
        };
        const auto writesOf = [&info](const std::string& name) {
            return std::find(info.writes.begin(), info.writes.end(), name) != info.writes.end();
        };

        // 読むリソースも書くリソースも「使った」扱いにする。
        for (const auto& read : info.reads) {
            touch(read, !writesOf(read));
        }
        for (const auto& write : info.writes) {
            touch(write, false);
        }
    }

    std::vector<RenderGraphResourceLifetime> lifetimes;
    lifetimes.reserve(byName.size());
    for (auto& [_, lifetime] : byName) {
        lifetimes.push_back(std::move(lifetime));
    }
    std::sort(lifetimes.begin(), lifetimes.end(),
        [](const RenderGraphResourceLifetime& a, const RenderGraphResourceLifetime& b) {
            if (a.firstPass != b.firstPass) {
                return a.firstPass < b.firstPass;
            }
            return a.name < b.name;
        });
    return lifetimes;
}

namespace {

/// 1 つのヒープの組に置く資源の入力。items と lifetimes の添字の対応を持つ。
struct PlacementGroup {
    std::vector<TransientPackItem> items; ///< 詰める資源。
    std::vector<size_t> owner;            ///< items の添字 → lifetimes の添字。
};

/// 詰めた結果を lifetimes へ書き戻し、ヒープの計画を heaps の末尾へ足す。shared はそのヒープの組がビューをまたいで共有されるか。
void ApplyPacking(const PlacementGroup& group, bool shared, std::vector<RenderGraphResourceLifetime>& lifetimes,
                  std::vector<RenderGraphHeapLayout>& heaps)
{
    const TransientPackResult packed = PackTransientItems(group.items);
    // 同じ位置に置いた資源の寿命が重なっていないことを、デバッグビルドで必ず確かめる。
    assert(VerifyTransientPacking(group.items, packed));
    const size_t heapBase = heaps.size();
    for (size_t index = 0; index < group.items.size(); ++index) {
        RenderGraphResourceLifetime& lifetime = lifetimes[group.owner[index]];
        lifetime.heapIndex = static_cast<int>(heapBase + packed.placements[index].heap);
        lifetime.heapOffset = packed.placements[index].offset;
        lifetime.placedBytes = group.items[index].sizeBytes;
        lifetime.placedAlignment = group.items[index].alignment;
        lifetime.sharesMemory = packed.placements[index].sharesMemory;
    }
    for (RenderGraphHeapLayout layout : packed.heaps) {
        layout.shared = shared;
        heaps.push_back(layout);
    }
}

} // namespace

void RenderGraphPlanner::PlaceLifetimes(std::vector<RenderGraphResourceLifetime>& lifetimes,
                                        std::vector<RenderGraphHeapLayout>& heaps) const
{
    // ヒープに置ける資源だけを集め、大きさを問い合わせる。
    // 共有してよい資源 (allowAliasing) はビューをまたいで使い回すヒープへ、そうでない資源 (グラフの後に読まれるもの) はこのビュー専用のヒープへ分けて詰める。
    PlacementGroup sharedGroup;
    PlacementGroup privateGroup;
    for (size_t index = 0; index < lifetimes.size(); ++index) {
        const RenderGraphResourceLifetime& lifetime = lifetimes[index];
        if (!IsPlaceable(lifetime.desc)) {
            continue;
        }
        const RenderGraphAllocationInfo info = m_allocation ? m_allocation(lifetime.desc) : EstimateAllocation(lifetime.desc);
        if (info.sizeBytes == 0) {
            continue;
        }
        TransientPackItem item;
        item.firstPass = lifetime.firstPass;
        item.lastPass = lifetime.lastPass;
        item.sizeBytes = info.sizeBytes;
        item.alignment = info.alignment;
        item.heapClass = info.heapClass;
        item.exclusive = !lifetime.desc.allowAliasing;
        PlacementGroup& group = item.exclusive ? privateGroup : sharedGroup;
        group.items.push_back(item);
        group.owner.push_back(index);
    }
    // 共有するヒープを先に並べる。
    heaps.clear();
    ApplyPacking(sharedGroup, true, lifetimes, heaps);
    ApplyPacking(privateGroup, false, lifetimes, heaps);
}

std::vector<RenderGraphResourceLifetime> RenderGraphPlanner::AnalyzeLifetimes(
    const RenderGraphDeclaration& declaration, const std::vector<size_t>& order,
    const std::vector<RenderGraphQueueRun>& queueRuns, std::vector<RenderGraphHeapLayout>& heaps) const
{
    // 寿命を求め、そこからヒープ上の置き場所を決める。
    auto lifetimes = CollectLifetimes(declaration, order);
    // 別のキューの区間が触る資源は、描画キューが完了を待つまで GPU が使っているかもしれない。その間は生きているものとして詰める。
    ExtendLifetimesOverQueueRuns(declaration, order, queueRuns, lifetimes);
    PlaceLifetimes(lifetimes, heaps);
    return lifetimes;
}

} // namespace fbzz::renderer
