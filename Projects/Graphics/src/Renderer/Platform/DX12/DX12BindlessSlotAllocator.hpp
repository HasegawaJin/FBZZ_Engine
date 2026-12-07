/// @file    DX12BindlessSlotAllocator.hpp
/// @brief   永続 bindless 記述子の枠の確保・フェンス通過後の返却を管理する台帳 (GPU を使わない)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief 枠番号の確保と、GPU が参照し終えるまで再利用を遅らせる返却の台帳。
/// @note 記述子ヒープそのもの (DX12DescriptorHeaps) から分けた理由: 台帳の規則 (枯渇時の縮退・フェンス通過前は再利用しない)
/// @note       はデバイスなしで検証でき、ヒープの作成とは独立に壊れうるため。
/// @note 描画スレッド専用。
class DX12BindlessSlotAllocator final {
public:
    /// @brief 枠が無い・無効な枠を表す値。シェーダー側の無効添字と一致する。
    static constexpr uint32_t INVALID_INDEX = 0xFFFFFFFFu;

    /// @brief 台帳を空にし、容量を設定する。
    /// @param[in] capacity 確保できる枠の総数。
    FBZZ_GRAPHICS_API void Reset(uint32_t capacity);

    /// @brief 枠を 1 つ確保する。返却済みの枠を優先し、無ければ未使用の先頭から配る。
    /// @return 枠の添字。枯渇していれば INVALID_INDEX (縮退であって異常終了ではない。ログは 1 度だけ)。
    [[nodiscard]] FBZZ_GRAPHICS_API uint32_t Allocate();

    /// @brief 枠を返却待ちにする。retireFenceValue を完了値が通過するまで再利用しない。
    /// @param[in] index 返す枠。INVALID_INDEX や容量外は無視する。
    /// @param[in] retireFenceValue 直前までの記録が枠を読み得る最後のフェンス値。
    FBZZ_GRAPHICS_API void Free(uint32_t index, uint64_t retireFenceValue);

    /// @brief フェンス値を通過した返却待ちの枠をフリーリストへ戻す。
    /// @param[in] completedFenceValue GPU が完了したフェンス値。
    FBZZ_GRAPHICS_API void CollectCompleted(uint64_t completedFenceValue);

    [[nodiscard]] uint32_t GetCapacity() const { return m_capacity; }
    /// @return 使用中の枠数 (確保済みから、再利用可能なフリーリストの数を引いた値。返却待ちは使用中に数える)。
    [[nodiscard]] uint32_t GetUsage() const { return m_nextSlot - static_cast<uint32_t>(m_freeList.size()); }
    /// @return 返却待ちの枠数。
    [[nodiscard]] uint32_t GetPendingFreeCount() const { return static_cast<uint32_t>(m_pendingFrees.size()); }

private:
    /// @brief フェンス通過待ちの返却 1 件。
    struct PendingFree {
        uint32_t index = 0; ///< 返却する枠の添字。
        uint64_t fenceValue = 0; ///< この値を完了値が通過したら再利用してよい。
    };

    uint32_t m_capacity = 0; ///< 確保できる枠の総数。
    /// @note 未使用の先頭は bump、返却は fence 通過後にフリーリストへ戻す。
    uint32_t m_nextSlot = 0; ///< 未使用の先頭の添字。
    bool m_exhaustionReported = false; ///< 枯渇をログに出したか。洪水を避けるため 1 度だけ出す。
    std::vector<uint32_t> m_freeList; ///< 再利用できる枠。
    std::vector<PendingFree> m_pendingFrees; ///< フェンス通過待ちの返却。
};

} // namespace fbzz::renderer
