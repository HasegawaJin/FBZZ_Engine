/// @file    FrameAllocator.hpp
/// @brief   1 フレーム内の一時メモリを管理する専用アロケータ。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note EndFrame で領域をリセットし、フレーム内の一時メモリをまとめて再利用する。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Allocators/LinearAllocator.hpp"

#include <cstdint>

namespace fbzz::core {

/// @brief ゲームループ単位で使い捨てる一時メモリ領域。
/// @note レンダリングリストや一時的な計算結果はフレームを跨がないため、明示的な個別解放を不要にする。
class FrameAllocator final : public Allocator {
public:
    FrameAllocator() = default;
    ~FrameAllocator() override = default;

    FrameAllocator(const FrameAllocator&)            = delete;
    FrameAllocator& operator=(const FrameAllocator&) = delete;

    FrameAllocator(FrameAllocator&&) noexcept = default;
    FrameAllocator& operator=(FrameAllocator&&) noexcept = default;

    /// @brief capacity バイトの連続領域を確保して使用可能にする。
    /// @param[in] capacity 管理する領域の総バイト数。0 は無効。
    /// @return 領域を確保できたら true。失敗時は未初期化のまま。
    /// @note 初期化済みなら先に Shutdown してから確保し直す。
    [[nodiscard]] FBZZ_CORE_API bool Initialize(std::size_t capacity);
    /// @brief 管理領域を解放し、統計を含む状態を未初期化へ戻す。
    FBZZ_CORE_API void Shutdown();

    /// @brief フレームの開始を記録し、フレーム番号を 1 進める。
    FBZZ_CORE_API void BeginFrame();
    /// @brief フレーム内の確保をすべて破棄し、次フレームで領域を再利用できるようにする。
    FBZZ_CORE_API void EndFrame();

    /// @brief 領域の未使用部分から alignment 境界に揃えて確保する。
    /// @param[in] size 要求バイト数。0 は無効。
    /// @param[in] alignment 返す先頭の整列境界（バイト）。2 のべき乗であること。
    /// @return 確保した領域の先頭。未初期化・容量不足・不正な引数では nullptr。
    [[nodiscard]] FBZZ_CORE_API void* Allocate(std::size_t size,
                                 std::size_t alignment = alignof(std::max_align_t)) override;
    /// @brief 個別の返却は行わない。領域の再利用は EndFrame / Reset が一括で行う。
    /// @param[in] ptr Allocate が返したポインター。所有を確認するだけで状態は変えない。
    FBZZ_CORE_API void Free(void* ptr) override;
    /// @brief 確保をすべて破棄して先頭へ戻し、確保回数と使用量を 0 にする。
    FBZZ_CORE_API void Reset() override;

    /// @brief ptr が確保済み領域の範囲内かを返す。
    /// @param[in] ptr 判定するポインター。
    /// @return 管理領域内なら true。未初期化または nullptr なら false。
    [[nodiscard]] FBZZ_CORE_API bool Owns(const void* ptr) const override;
    [[nodiscard]] FBZZ_CORE_API MemoryStats GetStats() const override;
    [[nodiscard]] bool IsInitialized() const { return m_allocator.IsInitialized(); }

private:
    LinearAllocator m_allocator; ///< フレーム内の確保領域を所有し、境界で一括再利用する。
    std::uint64_t m_frameIndex = 0; ///< BeginFrame で進むフレーム番号。Shutdown で 0 へ戻る。
};

} // namespace fbzz::core
