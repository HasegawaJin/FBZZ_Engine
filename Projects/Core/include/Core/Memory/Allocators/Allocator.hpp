/// @file    Allocator.hpp
/// @brief   カスタムアロケータ共通インターフェースと補助 API。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note 各アロケータを同じ呼び出し形で扱い、所有権と統計取得の入口を揃える。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Diagnostics/AllocationInfo.hpp"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace fbzz::core {

/// @brief アロケータの使用量を外部へ公開するための共通統計。
/// @note エディタやデバッグログから、断片化や一時メモリの過剰使用を早期に発見できるようにする。
struct MemoryStats {
    std::size_t capacity        = 0; ///< 管理領域の総容量（バイト）。
    std::size_t used            = 0; ///< 現在の使用量（バイト）。アロケータの占有量には位置合わせの余白も含む。
    std::size_t peakUsed        = 0; ///< 記録した使用量の最大値（バイト）。タグを合算する場合は各タグの最大値の合計。
    std::size_t allocationCount = 0; ///< 直近のリセット以降に成功した確保の回数。
    std::size_t freeCount       = 0; ///< 直近のリセット以降に記録した個別解放の回数。
    std::size_t activeCount     = 0; ///< 個別の確保と解放を追跡する場合の未解放件数。
};

/// @brief すべてのアロケータが満たす最小契約。
/// @note Allocate は容量不足時 nullptr、Free は実装によって no-op または解放、Reset は一括再利用を行う。
class Allocator {
public:
    virtual ~Allocator() = default;

    Allocator(const Allocator&)            = delete;
    Allocator& operator=(const Allocator&) = delete;

    /// @brief size バイトの領域を alignment 境界で確保する。
    /// @param[in] size 要求バイト数。0 は無効。
    /// @param[in] alignment 返す先頭の整列境界（バイト）。2 のべき乗であること。
    /// @return 確保した領域の先頭。容量不足や不正な引数では nullptr。
    [[nodiscard]] virtual void* Allocate(std::size_t size,
                                         std::size_t alignment = alignof(std::max_align_t)) = 0;
    /// @brief Allocate で得た領域を返す。
    /// @param[in] ptr Allocate が返したポインター。nullptr は何もしない。
    /// @note 実際に再利用されるかは実装による（LinearAllocator は Reset まで再利用しない）。
    virtual void Free(void* ptr) = 0;
    /// @brief 確保済みの領域をすべて破棄し、初期化直後の状態へ戻す。
    virtual void Reset() = 0;

    /// @brief ptr がこのアロケータの管理領域に含まれるかを返す。
    /// @param[in] ptr 判定するポインター。
    /// @return 管理領域内なら true。未初期化または nullptr なら false。
    [[nodiscard]] virtual bool Owns(const void* ptr) const = 0;
    /// @brief 現在の使用量と確保回数の統計を返す。
    /// @return 呼び出し時点の統計のコピー。
    [[nodiscard]] virtual MemoryStats GetStats() const = 0;

protected:
    Allocator() = default;
    Allocator(Allocator&&) noexcept = default;
    Allocator& operator=(Allocator&&) noexcept = default;
};

/// @brief 2 の累乗アラインメントかを調べる共通ヘルパー。
/// @param[in] value 調べる値。
/// @return value が 2 の累乗なら true。0 は false。
/// @note std::align とビット丸めは 2 の累乗を前提とするため、assert と戻り値の両方で防御する。
[[nodiscard]] FBZZ_CORE_API bool IsPowerOfTwo(std::size_t value);

/// @brief size を alignment 境界へ切り上げる。固定長プールの stride 計算など、次要素の先頭も正しく整列させたい場面で使う。
/// @param[in] size 切り上げる前のバイト数。
/// @param[in] alignment 境界のバイト数。2 の累乗であること。
/// @return alignment の倍数へ切り上げたバイト数。
[[nodiscard]] FBZZ_CORE_API std::size_t AlignSize(std::size_t size, std::size_t alignment);

/// @brief ptr が [base, base + capacity) に入っているかを返す。各アロケータの Owns が共有する範囲判定。
/// @param[in] base 管理領域の先頭。nullptr (未初期化) なら false。
/// @param[in] capacity 管理領域の総バイト数。
/// @param[in] ptr 判定するポインター。nullptr なら false。
[[nodiscard]] FBZZ_CORE_API bool IsInsideRegion(const std::uint8_t* base, std::size_t capacity, const void* ptr);

/// @brief Allocate の引数検査。size が 0 でなく alignment が 2 の累乗なら true。
/// @param[in] size 要求バイト数。
/// @param[in] alignment 整列境界（バイト）。
/// @note 不正な値は assert で止め、Release では false を返して呼び出し側が nullptr を返せるようにする。
[[nodiscard]] FBZZ_CORE_API bool IsValidAllocateRequest(std::size_t size, std::size_t alignment);

/// @brief 統計のピーク使用量を更新する。
/// @param[in,out] stats 現在の使用量を読み、ピークがそれを下回れば更新する統計。
/// @note 各アロケータで同じピーク計算を重複させず、意味を統一する。
FBZZ_CORE_API void UpdatePeak(MemoryStats& stats);

/// @brief allocator からメモリを確保して T を構築する。
/// @param[in,out] allocator 領域を確保するアロケータ。
/// @param[in] args T のコンストラクタへ転送する引数。
/// @return 構築した T。確保に失敗したら nullptr。破棄は DestroyObject で行う。
/// @note 直接 new を使わず、アロケータ所有の領域へオブジェクトを配置できるようにする。
template <class T, class... Args>
[[nodiscard]] T* CreateObject(Allocator& allocator, Args&&... args)
{
    void* memory = allocator.Allocate(sizeof(T), alignof(T));
    if (memory == nullptr) {
        return nullptr;
    }

    return std::construct_at(static_cast<T*>(memory), std::forward<Args>(args)...);
}

/// @brief T のデストラクタを呼んでから、対応するアロケータへメモリを返す。
/// @param[in,out] allocator 領域を返す先のアロケータ。確保したものと同じであること。
/// @param[in] ptr 破棄する T。nullptr なら何もしない。
/// @note LinearAllocator の Free は no-op なので、破棄だけ行い実メモリは Reset で再利用される。
template <class T>
void DestroyObject(Allocator& allocator, T* ptr)
{
    if (ptr == nullptr) {
        return;
    }

    std::destroy_at(ptr);
    allocator.Free(ptr);
}

} // namespace fbzz::core
