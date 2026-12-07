/// @file    DX12BindlessSlotAllocator.cpp
/// @brief   永続 bindless 記述子の枠の確保・返却待ち・フェンス通過後の再利用。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12BindlessSlotAllocator.hpp"
#include <Core/Logger/Logger.hpp>
#include <algorithm>

namespace fbzz::renderer {

void DX12BindlessSlotAllocator::Reset(uint32_t capacity)
{
    // 永続 bindless の台帳もヒープと一緒に捨てる。残すと再初期化後に «存在しないヒープの
    // 添字» を配ってしまい、デバイスロストからの復帰で真っ黒に描画される形で出る。
    m_capacity = capacity;
    m_nextSlot = 0;
    m_exhaustionReported = false;
    m_freeList.clear();
    m_pendingFrees.clear();
}

uint32_t DX12BindlessSlotAllocator::Allocate()
{
    if (!m_freeList.empty()) {
        const uint32_t reused = m_freeList.back();
        m_freeList.pop_back();
        return reused;
    }
    if (m_nextSlot >= m_capacity) {
        // 枯渇は縮退であって異常終了ではない。ログの洪水を避けて一度だけ報告する。
        if (!m_exhaustionReported) {
            FBZZ_LOG_ERROR("DX12Context: bindless ディスクリプタ枯渇 (capacity=%u)。"
                           "以降のテクスチャはディスクリプタテーブル経路で描画します",
                           m_capacity);
            m_exhaustionReported = true;
        }
        return INVALID_INDEX;
    }
    return m_nextSlot++;
}

void DX12BindlessSlotAllocator::Free(uint32_t index, uint64_t retireFenceValue)
{
    if (index == INVALID_INDEX || index >= m_capacity) {
        return;
    }
    // 直前まで記録したコマンドリストがこの添字を読む可能性があるため、フェンスを
    // 通過するまで再利用させない。寿命規則は `DeferRelease` と完全に揃える
    // (呼び出し側が DX12FrameSync::GetRetirementFenceValue を渡す)。
    m_pendingFrees.push_back({index, retireFenceValue});
}

void DX12BindlessSlotAllocator::CollectCompleted(uint64_t completedFenceValue)
{
    // 通過済みの bindless 枠をフリーリストへ戻す。リソース本体と同じフェンスで守る。
    const auto firstLive = std::remove_if(
        m_pendingFrees.begin(), m_pendingFrees.end(),
        [this, completedFenceValue](const PendingFree& entry) {
            if (entry.fenceValue > completedFenceValue) {
                return false;
            }
            m_freeList.push_back(entry.index);
            return true;
        });
    m_pendingFrees.erase(firstLive, m_pendingFrees.end());
}

} // namespace fbzz::renderer
