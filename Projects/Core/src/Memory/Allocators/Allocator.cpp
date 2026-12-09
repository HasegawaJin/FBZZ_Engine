/// @file    Allocator.cpp
/// @brief   アロケータ共通ヘルパーの実装。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note アラインメント検証と統計更新の意味を全アロケータで揃える。
#include "Core/Memory/Allocators/Allocator.hpp"

namespace fbzz::core {

bool IsPowerOfTwo(std::size_t value)
{
    return value != 0 && (value & (value - 1)) == 0;
}

std::size_t AlignSize(std::size_t size, std::size_t alignment)
{
    assert(IsPowerOfTwo(alignment));

    if (!IsPowerOfTwo(alignment)) {
        return size;
    }

    // 例えば境界が 8 バイトなら 7 を足して下位 3 ビットを消す。これで元のサイズ以上となる最小の 8 の倍数へ切り上がる。
    const std::size_t mask = alignment - 1;
    return (size + mask) & ~mask;
}

bool IsInsideRegion(const std::uint8_t* base, std::size_t capacity, const void* ptr)
{
    if (base == nullptr || ptr == nullptr) {
        return false;
    }

    const auto* bytePtr = static_cast<const std::uint8_t*>(ptr);
    return bytePtr >= base && bytePtr < (base + capacity);
}

bool IsValidAllocateRequest(std::size_t size, std::size_t alignment)
{
    assert(size > 0);
    assert(IsPowerOfTwo(alignment));

    return size != 0 && IsPowerOfTwo(alignment);
}

void UpdatePeak(MemoryStats& stats)
{
    if (stats.used > stats.peakUsed) {
        stats.peakUsed = stats.used;
    }
}

} // namespace fbzz::core
