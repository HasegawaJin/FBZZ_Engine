/// @file    TransientResources.cpp
/// @brief   レンダーグラフが所有する一時資源の作成・活性化・返却。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <Graphics/Frame/Resources/TransientResources.hpp>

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

bool TransientResources::Reconcile(ResourceManager& resources, const RenderGraphExecutionReport& report)
{
    // 配置 (名前・形・位置・ヒープの大きさ) が前回と同じなら、実体はそのまま使う。変わったときだけ、全部を返して作り直す。
    std::vector<LayoutKey> keys = MakeKeys(report);
    std::vector<uint64_t> heapSizes;
    for (const auto& heap : report.heaps) {
        heapSizes.push_back(heap.sizeBytes);
    }
    const bool same = m_owner == resources.GetInstanceId() && keys == m_keys && heapSizes == m_heapSizes;
    if (!same) {
        Release(resources);
        m_keys = std::move(keys);
        m_heapSizes = std::move(heapSizes);
        m_owner = resources.GetInstanceId();
        Create(resources, report);
        m_firstUse = true;
    }
    BuildActivations(report);
    return !same;
}

void TransientResources::Create(ResourceManager& resources, const RenderGraphExecutionReport& report)
{
    // ヒープを種類ごとに作ってから、置く資源を作る。ヒープを作れなければ nullptr のまま残し、資源は通常の確保に倒す。
    for (const auto& layout : report.heaps) {
        ResourceHeapDesc desc;
        desc.sizeBytes = layout.sizeBytes;
        desc.kind = static_cast<ResourceHeapKind>(layout.heapClass);
        desc.name = "RenderGraphTransientHeap";
        m_heaps.push_back(resources.RenderTargets().CreateHeap(desc));
    }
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
        CreateItem(resources, item);
        // 最初に触るのが「読むだけ」の資源は、前の中身 (未定義) を読む疑いがある。計画が変わったときだけ警告する。
        if (lifetime.firstTouchReads) {
            FBZZ_LOG_WARN("RenderGraph: transient '%s' is read before any pass writes it (contents are undefined)", item.name.c_str());
        }
        m_items.push_back(std::move(item));
    }
}

void TransientResources::CreateItem(ResourceManager& resources, Item& item)
{
    // ヒープがあれば置き、無ければ (作れなかった・置けなかった) 通常の確保で作る。
    IResourceHeap* const heap = static_cast<size_t>(item.heapIndex) < m_heaps.size() ? m_heaps[item.heapIndex].get() : nullptr;
    const auto& desc = item.desc;
    if (desc.kind == RenderGraphResourceKind::RenderTarget) {
        const RenderTargetDesc target = ToRenderTargetDesc(desc);
        item.target = heap ? resources.RenderTargets().CreatePlaced(desc.width, desc.height, target, *heap, item.offset)
                           : resources.RenderTargets().Create(desc.width, desc.height, target);
        return;
    }
    item.texture = heap ? resources.RenderTargets().CreatePlacedComputeTexture(desc.width, desc.height, *heap, item.offset)
                        : resources.RenderTargets().CreateComputeTexture(desc.width, desc.height);
}

void TransientResources::BuildActivations(const RenderGraphExecutionReport& report)
{
    // 資源ごとに「最初に使うパス」の直前へ活性化を置くため、実行順の位置 → パスの宣言順の添字を引いて並べ直す。
    size_t passCount = 0;
    for (const size_t passIndex : report.executionOrder) {
        passCount = (std::max)(passCount, passIndex + 1);
    }
    m_activations.assign(passCount, {});
    for (size_t itemIndex = 0; itemIndex < m_items.size(); ++itemIndex) {
        const auto lifetime = std::find_if(report.lifetimes.begin(), report.lifetimes.end(),
            [&](const RenderGraphResourceLifetime& candidate) { return candidate.name == m_items[itemIndex].name; });
        if (lifetime == report.lifetimes.end() || lifetime->firstPass < 0
            || static_cast<size_t>(lifetime->firstPass) >= report.executionOrder.size()) {
            continue;
        }
        m_activations[report.executionOrder[lifetime->firstPass]].push_back(static_cast<uint32_t>(itemIndex));
    }
}

void TransientResources::Bind(RenderResourceRegistry& registry) const
{
    for (const auto& item : m_items) {
        if (item.target.IsValid()) {
            registry.BindTarget(item.name, item.target);
        }
        if (item.texture.IsValid()) {
            registry.BindTexture(item.name, item.texture);
        }
    }
}

void TransientResources::ActivateBeforePass(size_t passIndex, IRenderContext& commands, ResourceManager& resources) const
{
    if (passIndex >= m_activations.size()) {
        return;
    }
    for (const uint32_t itemIndex : m_activations[passIndex]) {
        const Item& item = m_items[itemIndex];
        // 領域を共有する資源は、前の持ち主の中身が残っている。共有しない資源も、作った直後は未活性なので 1 度だけ行う。
        if (!item.sharesMemory && !m_firstUse) {
            continue;
        }
        if (item.target.IsValid()) {
            commands.ActivatePlacedRenderTarget(item.target, resources);
        }
        if (item.texture.IsValid()) {
            commands.ActivatePlacedTexture(item.texture, resources);
        }
    }
}

void TransientResources::Release(ResourceManager& resources)
{
    // 置いた資源を先に返し、そのあとでヒープを手放す。
    for (auto& item : m_items) {
        if (item.target.IsValid()) {
            resources.Release(item.target);
        }
        if (item.texture.IsValid()) {
            resources.Release(item.texture);
        }
    }
    m_items.clear();
    for (auto& heap : m_heaps) {
        resources.RenderTargets().ReleaseHeap(heap);
    }
    m_heaps.clear();
    m_keys.clear();
    m_heapSizes.clear();
    m_activations.clear();
    m_owner = 0;
    m_firstUse = true;
}

ResourceHandle<RenderTargetTag> TransientResources::FindTarget(std::string_view name) const
{
    const auto found = std::find_if(m_items.begin(), m_items.end(), [name](const Item& item) { return item.name == name; });
    return found == m_items.end() ? ResourceHandle<RenderTargetTag>{} : found->target;
}

ResourceHandle<TextureTag> TransientResources::FindTexture(std::string_view name) const
{
    const auto found = std::find_if(m_items.begin(), m_items.end(), [name](const Item& item) { return item.name == name; });
    return found == m_items.end() ? ResourceHandle<TextureTag>{} : found->texture;
}

uint64_t TransientResources::HeapBytes() const
{
    uint64_t total = 0;
    for (const auto& heap : m_heaps) {
        total += heap ? heap->GetSizeBytes() : 0;
    }
    return total;
}

} // namespace fbzz::renderer
