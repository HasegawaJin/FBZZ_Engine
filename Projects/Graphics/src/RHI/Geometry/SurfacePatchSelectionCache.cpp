/// @file    SurfacePatchSelectionCache.cpp
/// @brief   パッチ選択結果のキャッシュ (入力の署名で同じ選択を再利用する) と、ビューごとのキャッシュの貸し出し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "SurfacePatchLodInternal.hpp"
#include <Graphics/RHI/Geometry/SurfacePatchLod.hpp>
#include <Math/Geometry/Frustum.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cfenv>
#include <cmath>
#include <queue>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <utility>


namespace fbzz::renderer {

using surface_patch_detail::CacheableInput;
using surface_patch_detail::MAX_CACHED_PATCHES;
using surface_patch_detail::MAX_CACHED_SELECTIONS;
using surface_patch_detail::MakeSelectionSignature;
using surface_patch_detail::SelectionSignature;

// キャッシュから、同じ入力の選択結果を探す (所有権は渡さず、ポインターで返す)。
const SurfacePatchSelection* SurfacePatchSelectionCache::Find(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view)
{
    return FindOwned(surface, settings, view).get();
}

// キャッシュから同じ入力の選択結果を探し、共有ポインターで返す。見つかったら、最近使ったことを記録する。入力がキャッシュ不可なら、キャッシュを空にして何も返さない。
std::shared_ptr<const SurfacePatchSelection> SurfacePatchSelectionCache::FindOwned(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view)
{
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return {};
    }
    const SelectionSignature signature = MakeSelectionSignature(surface, settings, view);
    for (auto& entry : m_entries) {
        if (entry.signatureSize != signature.size || entry.signature != signature.words) {
            continue;
        }
        entry.lastUse = ++m_useClock;
        return entry.selection;
    }
    return nullptr;
}

// 選択結果をコピーしてキャッシュに保存する。大きすぎるものは保存しない。
void SurfacePatchSelectionCache::Store(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view,
    const SurfacePatchSelection& selection)
{
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return;
    }
    if (selection.patches.size() > MAX_CACHED_PATCHES) {
        return;
    }
    (void)Store(surface, settings, view, SurfacePatchSelection(selection));
}

// 選択結果をキャッシュに保存する (ムーブ版)。同じ署名の古いものは置き換え、件数やパッチ数が上限を超えるなら、最も古く使われたものから捨てる。
std::shared_ptr<const SurfacePatchSelection> SurfacePatchSelectionCache::Store(const SurfacePatchSurface& surface,
    const SurfacePatchLodSettings& settings, const SurfacePatchView& view, SurfacePatchSelection&& selection)
{
    auto owned = std::make_shared<const SurfacePatchSelection>(std::move(selection));
    if (!CacheableInput(surface, settings, view)) {
        Clear();
        return owned;
    }
    const auto capacity = owned->patches.capacity();
    if (capacity > MAX_CACHED_PATCHES) {
        return owned;
    }
    const SelectionSignature signature = MakeSelectionSignature(surface, settings, view);
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if (it->signatureSize != signature.size || it->signature != signature.words) {
            continue;
        }
        m_cachedPatchCapacity -= it->selection->patches.capacity();
        m_entries.erase(it);
        break;
    }
    while (!m_entries.empty() && (m_entries.size() >= MAX_CACHED_SELECTIONS
        || m_cachedPatchCapacity + capacity > MAX_CACHED_PATCHES)) {
        const auto oldest = std::min_element(m_entries.begin(), m_entries.end(),
            [](const Entry& a, const Entry& b) { return a.lastUse < b.lastUse; });
        m_cachedPatchCapacity -= oldest->selection->patches.capacity();
        m_entries.erase(oldest);
    }
    Entry entry;
    entry.signature = signature.words;
    entry.signatureSize = signature.size;
    entry.selection = owned;
    entry.lastUse = ++m_useClock;
    m_cachedPatchCapacity += capacity;
    m_entries.push_back(std::move(entry));
    return owned;
}

// キャッシュをすべて空にする。
void SurfacePatchSelectionCache::Clear()
{
    m_entries.clear();
    m_cachedPatchCapacity = 0;
    m_useClock = 0;
}

// 別のキャッシュと中身を入れ替える。借りた間だけ実行側のキャッシュへ中身を移し、返すときに戻すのに使う。
void SurfacePatchSelectionCache::Swap(SurfacePatchSelectionCache& other) noexcept
{
    m_entries.swap(other.m_entries);
    std::swap(m_cachedPatchCapacity, other.m_cachedPatchCapacity);
    std::swap(m_useClock, other.m_useClock);
}

bool SurfacePatchSelectionCacheOwner::RetireStaleSlots(const ViewKey& key)
{
    bool busyView = false;
    for (auto& slot : m_slots) {
        const bool sameOwner = slot.occupied && slot.key.resourceOwner == key.resourceOwner;
        const bool sameView = sameOwner && slot.key.view == key.view
            && slot.key.outputId == key.outputId && slot.key.outputGeneration == key.outputGeneration;
        if (sameOwner && (slot.key.resourceEpoch != key.resourceEpoch
            || (sameView && slot.key.sceneGeneration != key.sceneGeneration))) {
            if (slot.inUse) {
                slot.discardOnReturn = true;
            } else {
                slot.cache.Clear();
                slot.occupied = false;
            }
        }
        if (sameView && slot.inUse) {
            busyView = true;
        }
    }
    return busyView;
}

SurfacePatchSelectionCacheOwner::Slot* SurfacePatchSelectionCacheOwner::ChooseSlot(const ViewKey& key)
{
    Slot* chosen = nullptr;
    for (auto& slot : m_slots) {
        if (slot.inUse) {
            continue;
        }
        if (slot.occupied && slot.key == key) {
            return &slot;
        }
        if (!chosen || (!slot.occupied && chosen->occupied)
            || (slot.occupied == chosen->occupied && slot.lastUse < chosen->lastUse)) {
            chosen = &slot;
        }
    }
    return chosen;
}

// ビューごとのキャッシュを借りる。同じ所有者・世代の古いスロットは破棄し、同じビューが使用中なら借りられない (空の Lease になる)。
// 空きの中から、同じキーのスロットか、最も長く使われていないスロットを選んで、実行側のキャッシュへ中身を入れ替える。
SurfacePatchSelectionCacheOwner::Lease::Lease(SurfacePatchSelectionCacheOwner& owner, const ViewKey& key,
    SurfacePatchSelectionCache& execution)
{
    if (owner.RetireStaleSlots(key)) {
        return;
    }
    Slot* chosen = owner.ChooseSlot(key);
    if (!chosen) {
        return;
    }
    if (!chosen->occupied || !(chosen->key == key)) {
        chosen->cache.Clear();
    }
    chosen->key = key;
    chosen->occupied = chosen->inUse = true;
    chosen->discardOnReturn = false;
    chosen->lastUse = ++owner.m_useClock;
    execution.Swap(chosen->cache);
    m_slot = chosen;
    m_execution = &execution;
}

// 借りたキャッシュを返す。中身を元のスロットへ戻し、破棄の印があればそのスロットを空にする。
SurfacePatchSelectionCacheOwner::Lease::~Lease()
{
    if (!m_slot) {
        return;
    }
    m_execution->Swap(m_slot->cache);
    if (m_slot->discardOnReturn) {
        m_slot->cache.Clear();
        m_slot->occupied = false;
        m_slot->discardOnReturn = false;
    }
    m_slot->inUse = false;
}

// キャッシュを借りる窓口。
SurfacePatchSelectionCacheOwner::Lease SurfacePatchSelectionCacheOwner::Borrow(
    const ViewKey& key, SurfacePatchSelectionCache& execution)
{
    return Lease(*this, key, execution);
}

// すべてのスロットを空にする。使用中のものは、返されたときに破棄する。
void SurfacePatchSelectionCacheOwner::Clear()
{
    for (auto& slot : m_slots) {
        if (slot.inUse) {
            slot.discardOnReturn = true;
            continue;
        }
        slot.cache.Clear();
        slot.occupied = false;
    }
}

} // namespace fbzz::renderer
