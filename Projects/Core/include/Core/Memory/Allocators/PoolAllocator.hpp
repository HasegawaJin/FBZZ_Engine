/// @file    PoolAllocator.hpp
/// @brief   固定長ブロックを再利用するプールアロケータ。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note Component など同サイズのオブジェクトを頻繁に生成破棄する場面の断片化を抑える。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Allocators/Allocator.hpp"

#include <cstdint>

namespace fbzz::core {

/// @brief 同じサイズのブロックだけを扱う高速アロケータ。
/// @note 汎用ヒープより用途を狭める代わりに、空きリスト 1 本で O(1) の Allocate/Free を実現する。
class PoolAllocator final : public Allocator {
public:
    PoolAllocator() = default;
    FBZZ_CORE_API ~PoolAllocator() override;

    PoolAllocator(const PoolAllocator&)            = delete;
    PoolAllocator& operator=(const PoolAllocator&) = delete;

    FBZZ_CORE_API PoolAllocator(PoolAllocator&& other) noexcept;
    FBZZ_CORE_API PoolAllocator& operator=(PoolAllocator&& other) noexcept;

    /// @brief blockCount 個の固定長ブロックを確保し、すべて空きリストへ載せる。
    /// @param[in] blockSize 1 ブロックに利用者が書き込める最大バイト数。0 は無効。
    /// @param[in] blockCount ブロックの総数。0 は無効。
    /// @param[in] alignment ブロック先頭の整列境界（バイト）。2 のべき乗であること。
    /// @return 確保に成功したら true。サイズの算術がオーバーフローする場合も false。
    /// @note 空きリストの節を置くため、実際の境界とブロック間隔は sizeof/alignof(FreeNode) 以上に切り上がる。
    [[nodiscard]] FBZZ_CORE_API bool Initialize(std::size_t blockSize,
                                  std::size_t blockCount,
                                  std::size_t alignment = alignof(std::max_align_t));
    /// @brief プール領域を解放し、状態を未初期化へ戻す。
    FBZZ_CORE_API void Shutdown();

    /// @brief 空きブロックを 1 つ返す。
    /// @param[in] size 利用者が使う大きさ。BlockSize() 以下であること。
    /// @param[in] alignment 要求する整列境界。初期化時の境界以下の 2 のべき乗であること。
    /// @return ブロックの先頭。条件を満たさない、または空きが無ければ nullptr。
    [[nodiscard]] FBZZ_CORE_API void* Allocate(std::size_t size,
                                 std::size_t alignment = alignof(std::max_align_t)) override;
    /// @brief 大きさと境界の検査を省き、空きリストの先頭ブロックを取り出す。
    /// @return ブロックの先頭。空きが無ければ nullptr。
    [[nodiscard]] FBZZ_CORE_API void* AllocateBlock();
    /// @brief ブロックを空きリストの先頭へ戻す。
    /// @param[in] ptr Allocate / AllocateBlock が返したブロック。nullptr は何もしない。
    FBZZ_CORE_API void Free(void* ptr) override;
    /// @brief すべてのブロックを空きリストへ戻し、使用量と確保回数を 0 にする。
    FBZZ_CORE_API void Reset() override;

    /// @brief ptr がこのプールのブロック先頭かを返す。
    /// @param[in] ptr 判定するポインター。
    /// @return 領域内でブロック間隔の整数倍の位置なら true。ブロックの途中を指す場合は false。
    [[nodiscard]] FBZZ_CORE_API bool Owns(const void* ptr) const override;
    [[nodiscard]] MemoryStats GetStats() const override { return m_stats; }
    [[nodiscard]] bool IsInitialized() const { return m_memory != nullptr; }
    [[nodiscard]] std::size_t BlockSize() const { return m_blockSize; }
    [[nodiscard]] std::size_t BlockCount() const { return m_blockCount; }

private:
    /// @brief 未使用のプールブロックに重ねて置く空きリストの節。
    struct FreeNode {
        FreeNode* next = nullptr; ///< 次に再利用できるブロック。末尾では nullptr。
    };

    void* m_rawMemory = nullptr; ///< プールが所有する領域の原アドレス。解放時に使用する。
    std::uint8_t* m_memory = nullptr; ///< 位置合わせ後の最初のブロック。
    FreeNode* m_freeList = nullptr; ///< 次に確保する空きブロック。空きがなければ nullptr。
    std::size_t m_blockSize = 0; ///< 1 ブロックに利用者が書き込める最大バイト数。
    std::size_t m_blockCount = 0; ///< 同時に渡せる固定長ブロックの総数。
    std::size_t m_stride = 0; ///< ブロック先頭間のバイト数。空きリストの管理領域と位置合わせの余白を含む。
    std::size_t m_alignment = 0; ///< ブロック先頭の整列境界（バイト）。空きリストの節に必要な境界も満たす。
    MemoryStats m_stats; ///< ブロックの利用量と確保回数を記録する統計。
};

} // namespace fbzz::core
