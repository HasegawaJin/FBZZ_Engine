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
    // bindless の枠 (スロット) の台帳を初期状態へ戻す。
    // bindless とは、シェーダーが「ヒープ内の番号」でテクスチャを直接引ける方式のこと。
    // その番号 (添字) を配る係がこのクラスで、ヒープを作り直すときに一緒に呼ばれる。
    // 永続 bindless の台帳もヒープと一緒に捨てる。残すと再初期化後に «存在しないヒープの
    // 添字» を配ってしまい、デバイスロストからの復帰で真っ黒に描画される形で出る。
    // 新しいヒープが持てる枠の総数を覚え、配り始めの位置と状態を最初に戻す。
    m_capacity = capacity;
    m_nextSlot = 0;
    m_exhaustionReported = false;
    m_freeList.clear();
    m_pendingFrees.clear();
}

uint32_t DX12BindlessSlotAllocator::Allocate()
{
    // テクスチャ 1 枚分の bindless 枠 (ヒープ内の添字) を 1 つ配る。足りなければ INVALID_INDEX を返す。
    // 返却済みで再利用できる枠があれば、新しい枠を使い進める前にそちらを優先する。ヒープを無駄に使わないため。
    if (!m_freeList.empty()) {
        const uint32_t reused = m_freeList.back();
        m_freeList.pop_back();
        return reused;
    }
    // 再利用できる枠も、未使用の枠も残っていない (枯渇)。
    if (m_nextSlot >= m_capacity) {
        // 枯渇は縮退であって異常終了ではない。ログの洪水を避けて一度だけ報告する。
        if (!m_exhaustionReported) {
            FBZZ_LOG_ERROR("DX12Context: bindless descriptor exhaustion (capacity=%u). "
                           "Subsequent textures are drawn through the descriptor-table path",
                           m_capacity);
            m_exhaustionReported = true;
        }
        return INVALID_INDEX;
    }
    // まだ一度も配っていない枠を先頭から順に配る。
    return m_nextSlot++;
}

void DX12BindlessSlotAllocator::Free(uint32_t index, uint64_t retireFenceValue)
{
    // 不要になった枠の返却を受け付ける。すぐには再利用せず、GPU が使い終わるのを待つ予約として積む。
    // 無効な添字や範囲外の添字は台帳を壊すので無視する。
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
    // GPU が完了したフェンス値までの返却予約を探し、使い終わった枠を再利用できる一覧 (フリーリスト) へ移す。
    // フェンスは「ここまで GPU が終わった」ことを示す増え続ける番号。毎フレーム呼ばれる。
    // 通過済みの bindless 枠をフリーリストへ戻す。リソース本体と同じフェンスで守る。
    // 完了済みの予約だけを取り出して残りを詰める (remove_if の定番の使い方)。
    const auto firstLive = std::remove_if(
        m_pendingFrees.begin(), m_pendingFrees.end(),
        [this, completedFenceValue](const PendingFree& entry) {
            // この予約のフェンス値にまだ GPU が届いていない。GPU が読んでいるかもしれないので残す。
            if (entry.fenceValue > completedFenceValue) {
                return false;
            }
            m_freeList.push_back(entry.index);
            return true;
        });
    // 詰めた後ろの不要な部分を実際に削除する。
    m_pendingFrees.erase(firstLive, m_pendingFrees.end());
}

} // namespace fbzz::renderer
