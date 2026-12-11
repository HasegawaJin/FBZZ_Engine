/// @file    TransientHeapPool.cpp
/// @brief   ビューをまたいで共有する一時資源のヒープの作成・作り直し・返却。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include <Graphics/Frame/Resources/TransientHeapPool.hpp>

#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <algorithm>
#include <utility>

namespace fbzz::renderer {

uint64_t TransientHeapPool::Join()
{
    return m_nextMember++;
}

void TransientHeapPool::Request(uint64_t member, std::vector<Need> needs)
{
    m_requests[member] = std::move(needs);
}

void TransientHeapPool::Leave(ResourceManager& resources, uint64_t member)
{
    m_requests.erase(member);
    // 誰も使わなくなったら、ヒープも持ち続けない。
    if (m_requests.empty()) {
        ReleaseAll(resources);
    }
}

uint64_t TransientHeapPool::TargetBytes(uint32_t heapClass) const
{
    uint64_t target = 0;
    for (const auto& [member, needs] : m_requests) {
        (void)member;
        for (const Need& need : needs) {
            if (need.heapClass == heapClass) {
                target = (std::max)(target, need.sizeBytes);
            }
        }
    }
    return target;
}

TransientHeapPool::Lease TransientHeapPool::Acquire(ResourceManager& resources, uint32_t heapClass)
{
    auto found = std::find_if(m_slots.begin(), m_slots.end(), [heapClass](const Slot& slot) { return slot.heapClass == heapClass; });
    if (found == m_slots.end()) {
        m_slots.push_back(Slot{heapClass});
        found = m_slots.end() - 1;
    }
    Slot& slot = *found;
    const uint64_t target = TargetBytes(heapClass);
    if (slot.builtBytes == target) {
        return {slot.heap.get(), slot.epoch};
    }
    // 必要量の最大が変わったときだけ作り直す。前のヒープは返す (DX12 では GPU が使い終わるまで遅延解放される)。
    // 作れなかったときも builtBytes は更新するので、必要量が変わるまで毎フレーム作り直そうとはしない。
    resources.RenderTargets().ReleaseHeap(slot.heap);
    slot.builtBytes = target;
    slot.epoch = m_nextEpoch++;
    if (target != 0) {
        ResourceHeapDesc desc;
        desc.sizeBytes = target;
        desc.kind = static_cast<ResourceHeapKind>(heapClass);
        desc.name = "RenderGraphSharedTransientHeap";
        slot.heap = resources.RenderTargets().CreateHeap(desc);
    }
    return {slot.heap.get(), slot.epoch};
}

uint64_t TransientHeapPool::HeapBytes() const
{
    uint64_t total = 0;
    for (const Slot& slot : m_slots) {
        total += slot.heap ? slot.heap->GetSizeBytes() : 0;
    }
    return total;
}

void TransientHeapPool::CreateResources(ResourceManager&)
{
}

void TransientHeapPool::ReleaseResources(ResourceManager& resources)
{
    ReleaseAll(resources);
}

void TransientHeapPool::ReleaseAll(ResourceManager& resources)
{
    // epoch を進めてから空にする。このヒープへ置いた資源を持つビューは、次の Acquire で epoch の違いに気づいて作り直す。
    for (Slot& slot : m_slots) {
        resources.RenderTargets().ReleaseHeap(slot.heap);
        slot.builtBytes = 0;
        slot.epoch = m_nextEpoch++;
    }
}

} // namespace fbzz::renderer
