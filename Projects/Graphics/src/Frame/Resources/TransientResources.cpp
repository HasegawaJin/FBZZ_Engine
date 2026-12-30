/// @file    TransientResources.cpp
/// @brief   レンダーグラフが所有する一時資源の作成・活性化・返却。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <Graphics/Frame/Resources/TransientResources.hpp>

#include <Graphics/RHI/Resources/Textures/IRenderTarget.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Core/Logger/Logger.hpp>

#include <algorithm>
#include <utility>

namespace fbzz::renderer {
namespace {

/// 置いて実体を作る対象か。ヒープへ置く位置が決まった描画先とテクスチャだけ。
bool IsRealized(const RenderGraphResourceLifetime& lifetime)
{
    const auto kind = lifetime.desc.kind;
    return lifetime.heapIndex >= 0 && (kind == RenderGraphResourceKind::RenderTarget || kind == RenderGraphResourceKind::Texture);
}

/// 形の指定から描画先の記述を作る。
RenderTargetDesc ToRenderTargetDesc(const RenderGraphResourceDesc& desc)
{
    RenderTargetDesc target;
    target.colorCount = desc.colorCount;
    target.format = desc.format;
    target.withDepth = desc.withDepth;
    target.reversedZ = desc.reversedZ;
    target.withStencil = desc.withStencil;
    return target;
}

} // namespace

std::vector<TransientResources::LayoutKey> TransientResources::MakeKeys(const RenderGraphExecutionReport& report)
{
    // 計画のうち実体を作る資源だけを、配置の鍵にする。
    std::vector<LayoutKey> keys;
    for (const auto& lifetime : report.lifetimes) {
        if (!IsRealized(lifetime)) {
            continue;
        }
        const auto& desc = lifetime.desc;
        LayoutKey key;
        key.name = lifetime.name;
        key.kind = static_cast<uint32_t>(desc.kind);
        key.width = desc.width;
        key.height = desc.height;
        key.format = static_cast<uint32_t>(desc.format);
        key.colorCount = desc.colorCount;
        key.flags = (desc.withDepth ? 1u : 0u) | (desc.withStencil ? 2u : 0u) | (desc.reversedZ ? 4u : 0u);
        key.heapIndex = lifetime.heapIndex;
        key.offset = lifetime.heapOffset;
        keys.push_back(std::move(key));
    }
    return keys;
}

std::vector<TransientResources::HeapKey> TransientResources::MakeHeapKeys(const RenderGraphExecutionReport& report)
{
    std::vector<HeapKey> keys;
    for (const auto& heap : report.heaps) {
        keys.push_back({heap.heapClass, heap.shared, heap.sizeBytes});
    }
    return keys;
}

void TransientResources::Reconcile(ResourceManager& resources, const RenderGraphExecutionReport& report)
{
    // 配置 (名前・形・位置・ヒープの大きさ) が前回と同じなら、実体はそのまま使う。変わったときだけ、実体を返して計画し直す。
    std::vector<LayoutKey> keys = MakeKeys(report);
    std::vector<HeapKey> heapKeys = MakeHeapKeys(report);
    const bool sameOwner = m_owner == resources.GetInstanceId();
    if (!sameOwner || keys != m_keys || heapKeys != m_heapKeys) {
        // 別の資源管理へ移ったときは、すべて返して申告者の番号も捨てる (番号はその管理の中でだけ意味を持つ)。
        // 同じ管理のままなら申告は取り下げない。1 ビューだけのとき、取り下げると申告者が 0 人になって共有ヒープが返され、
        // 大きさが変わらない再計画でも作り直しになるため。新しい必要量は PlanItems が置き換えて申告する。
        if (sameOwner) {
            ReleasePlacement(resources);
        } else {
            Release(resources);
        }
        m_keys = std::move(keys);
        m_heapKeys = std::move(heapKeys);
        m_owner = resources.GetInstanceId();
        PlanItems(resources, report);
    }
}

void TransientResources::PlanItems(ResourceManager& resources, const RenderGraphExecutionReport& report)
{
    // ヒープの持ち方を決める。専用ヒープはここで作り、共有ヒープは必要量を申告するだけ (借りるのは Realize)。
    std::vector<TransientHeapPool::Need> needs;
    for (const auto& layout : report.heaps) {
        HeapSlot slot;
        slot.heapClass = layout.heapClass;
        slot.shared = layout.shared;
        slot.sizeBytes = layout.sizeBytes;
        if (layout.shared) {
            needs.push_back({layout.heapClass, layout.sizeBytes});
        } else {
            // ヒープを作れなければ nullptr のまま残し、資源は通常の確保に倒す。
            ResourceHeapDesc desc;
            desc.sizeBytes = layout.sizeBytes;
            desc.kind = static_cast<ResourceHeapKind>(layout.heapClass);
            desc.name = "RenderGraphTransientHeap";
            slot.owned = resources.RenderTargets().CreateHeap(desc);
            slot.heap = slot.owned.get();
        }
        m_heaps.push_back(std::move(slot));
    }
    RequestSharedHeaps(resources, std::move(needs));
    for (const auto& lifetime : report.lifetimes) {
        if (!IsRealized(lifetime)) {
            continue;
        }
        Item item;
        item.name = lifetime.name;
        item.desc = lifetime.desc;
        item.heapIndex = lifetime.heapIndex;
        item.offset = lifetime.heapOffset;
        item.placedBytes = lifetime.placedBytes;
        item.sharesMemory = lifetime.sharesMemory;
        // 最初に触るのが「読むだけ」の資源は、前の中身 (未定義) を読む疑いがある。計画が変わったときだけ警告する。
        if (lifetime.firstTouchReads) {
            FBZZ_LOG_WARN("RenderGraph: transient '%s' is read before any pass writes it (contents are undefined)", item.name.c_str());
        }
        m_items.push_back(std::move(item));
    }
}

void TransientResources::RequestSharedHeaps(ResourceManager& resources, std::vector<TransientHeapPool::Need> needs)
{
    // 共有ヒープを使わない計画になったら、申告を取り下げる (最後の申告者なら共有ヒープも返される)。
    if (needs.empty()) {
        if (m_member != 0) {
            if (auto* pool = resources.Lifetime().TryGetOwnedSystem<TransientHeapPool>()) {
                pool->Leave(resources, m_member);
            }
            m_member = 0;
        }
        return;
    }
    // まだ番号が無ければ受け取り、必要量を置き換えて申告する。大きさの最大が変わらなければ、共有ヒープは作り直されない。
    auto& pool = resources.Lifetime().AcquireOwnedSystem<TransientHeapPool>();
    if (m_member == 0) {
        m_member = pool.Join();
    }
    pool.Request(m_member, std::move(needs));
}

void TransientResources::Realize(ResourceManager& resources)
{
    // 共有ヒープは、他のビューの申告で作り直されることがある。epoch が変わっていたら、その上の実体を返して置き直す。
    if (m_member != 0) {
        auto& pool = resources.Lifetime().AcquireOwnedSystem<TransientHeapPool>();
        for (size_t index = 0; index < m_heaps.size(); ++index) {
            HeapSlot& slot = m_heaps[index];
            if (!slot.shared) {
                continue;
            }
            const TransientHeapPool::Lease lease = pool.Acquire(resources, slot.heapClass);
            if (slot.leased && lease.epoch == slot.epoch) {
                continue;
            }
            ReleaseItemsOn(resources, index);
            slot.heap = lease.heap;
            slot.epoch = lease.epoch;
            slot.leased = true;
        }
    }
    for (auto& item : m_items) {
        if (!item.created) {
            CreateItem(resources, item);
            item.created = true;
        }
    }
}

void TransientResources::ReleaseItemsOn(ResourceManager& resources, size_t heapIndex)
{
    for (auto& item : m_items) {
        if (static_cast<size_t>(item.heapIndex) != heapIndex || !item.created) {
            continue;
        }
        if (item.target.IsValid()) {
            resources.Release(item.target);
            item.target = {};
        }
        if (item.texture.IsValid()) {
            resources.Release(item.texture);
            item.texture = {};
        }
        item.created = false;
    }
}

void TransientResources::CreateItem(ResourceManager& resources, Item& item)
{
    // ヒープがあれば置き、無ければ (作れなかった・置けなかった) 通常の確保で作る。
    IResourceHeap* const heap = static_cast<size_t>(item.heapIndex) < m_heaps.size() ? m_heaps[item.heapIndex].heap : nullptr;
    const auto& desc = item.desc;
    if (desc.kind == RenderGraphResourceKind::RenderTarget) {
        const RenderTargetDesc target = ToRenderTargetDesc(desc);
        item.target = heap ? resources.RenderTargets().CreatePlaced(desc.width, desc.height, target, *heap, item.offset)
                           : resources.RenderTargets().Create(desc.width, desc.height, target);
        // どの一時資源もこの行で作られるので、作った場所の名前では見分けられない。描画グラフの論理名を付ける。
        if (auto* const created = resources.Get(item.target)) {
            created->SetDebugName(item.name);
        }
        return;
    }
    item.texture = heap ? resources.RenderTargets().CreatePlacedComputeTexture(desc.width, desc.height, *heap, item.offset)
                        : resources.RenderTargets().CreateComputeTexture(desc.width, desc.height);
    if (auto* const created = resources.Get(item.texture)) {
        created->SetDebugName(item.name);
    }
}

void TransientResources::Bind(RenderResourceRegistry& registry) const
{
    // 一時資源は計画の寿命 (名前) から作っているので、実体の種別に合わせて ID を作り直して束縛する。
    for (const auto& item : m_items) {
        if (item.target.IsValid()) {
            registry.BindTarget(GraphTargetId(item.name), item.target);
        }
        if (item.texture.IsValid()) {
            registry.BindTexture(GraphTextureId(item.name), item.texture);
        }
    }
}

void TransientResources::Release(ResourceManager& resources)
{
    // ビューの破棄。実体と専用ヒープを返し、共有ヒープの申告も取り下げる。共有ヒープは持ち主 (TransientHeapPool) が持ち、最後の申告者が去ったときに返す。
    ReleasePlacement(resources);
    RequestSharedHeaps(resources, {});
    m_owner = 0;
}

void TransientResources::ReleasePlacement(ResourceManager& resources)
{
    // 解像度の変更と再計画の置き直し。置いた資源を先に返し、そのあとで専用ヒープを手放す。
    // 共有ヒープの申告はここでは取り下げない。次の Reconcile が必要量を置き換えるので、最大が変わらなければ共有ヒープは作り直されない。
    for (auto& item : m_items) {
        if (item.target.IsValid()) {
            resources.Release(item.target);
        }
        if (item.texture.IsValid()) {
            resources.Release(item.texture);
        }
    }
    m_items.clear();
    for (auto& slot : m_heaps) {
        resources.RenderTargets().ReleaseHeap(slot.owned);
    }
    m_heaps.clear();
    m_keys.clear();
    m_heapKeys.clear();
}

ResourceHandle<RenderTargetTag> TransientResources::FindTarget(GraphTargetId id) const
{
    const auto found = std::find_if(m_items.begin(), m_items.end(), [id](const Item& item) { return item.name == id.Name(); });
    return found == m_items.end() ? ResourceHandle<RenderTargetTag>{} : found->target;
}

ResourceHandle<TextureTag> TransientResources::FindTexture(GraphTextureId id) const
{
    const auto found = std::find_if(m_items.begin(), m_items.end(), [id](const Item& item) { return item.name == id.Name(); });
    return found == m_items.end() ? ResourceHandle<TextureTag>{} : found->texture;
}

} // namespace fbzz::renderer
