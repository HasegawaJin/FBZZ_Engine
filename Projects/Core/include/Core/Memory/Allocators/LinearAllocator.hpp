/// @file    LinearAllocator.hpp
/// @brief   線形にメモリを切り出す一括解放型アロケータ。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note フレーム中の作業バッファなど、個別解放が不要な短命データに使う。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Allocators/Allocator.hpp"

#include <cstdint>

namespace fbzz::core {

/// @brief Allocate のたびに末尾を進め、Reset で先頭へ戻すアロケータ。
/// @note 一時メモリでは個別 Free の管理コストが不要で、一括再利用により断片化を避けられる。
class LinearAllocator final : public Allocator {
public:
    LinearAllocator() = default;
    FBZZ_CORE_API ~LinearAllocator() override;

    LinearAllocator(const LinearAllocator&)            = delete;
    LinearAllocator& operator=(const LinearAllocator&) = delete;

    FBZZ_CORE_API LinearAllocator(LinearAllocator&& other) noexcept;
    FBZZ_CORE_API LinearAllocator& operator=(LinearAllocator&& other) noexcept;

    /// @brief capacity バイトの連続領域を確保して使用可能にする。
    /// @param[in] capacity 管理する領域の総バイト数。0 は無効。
    /// @return 領域を確保できたら true。失敗時は未初期化のまま。
    /// @note 初期化済みなら先に Shutdown してから確保し直す。
    [[nodiscard]] FBZZ_CORE_API bool Initialize(std::size_t capacity);
    /// @brief 管理領域を解放し、統計を含む状態を未初期化へ戻す。
    FBZZ_CORE_API void Shutdown();

    /// @brief 領域の未使用部分から alignment 境界に揃えて確保する。
    /// @param[in] size 要求バイト数。0 は無効。
    /// @param[in] alignment 返す先頭の整列境界（バイト）。2 のべき乗であること。
    /// @return 確保した領域の先頭。未初期化・容量不足・不正な引数では nullptr。
    [[nodiscard]] FBZZ_CORE_API void* Allocate(std::size_t size,
                                 std::size_t alignment = alignof(std::max_align_t)) override;
    /// @brief 個別の返却は行わない。領域の再利用は Reset が一括で行う。
    /// @param[in] ptr Allocate が返したポインター。所有を確認するだけで状態は変えない。
    FBZZ_CORE_API void Free(void* ptr) override;
    /// @brief 確保をすべて破棄して先頭へ戻し、確保回数と使用量を 0 にする。
    FBZZ_CORE_API void Reset() override;

    /// @brief ptr が確保済み領域の範囲内かを返す。
    /// @param[in] ptr 判定するポインター。
    /// @return 管理領域内なら true。未初期化または nullptr なら false。
    [[nodiscard]] FBZZ_CORE_API bool Owns(const void* ptr) const override;
    [[nodiscard]] MemoryStats GetStats() const override { return m_stats; }
    [[nodiscard]] bool IsInitialized() const { return m_memory != nullptr; }

private:
    std::uint8_t* m_memory = nullptr; ///< このアロケータが所有する連続領域の先頭。
    std::size_t m_offset = 0; ///< 次の確保候補までの先頭からのバイト数。位置合わせの余白も含む。
    MemoryStats m_stats; ///< 領域の使用量と確保回数を記録する統計。
};

} // namespace fbzz::core
