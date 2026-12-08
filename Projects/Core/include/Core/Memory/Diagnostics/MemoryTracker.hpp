/// @file    MemoryTracker.hpp
/// @brief   メモリ使用量を用途タグ別に集計するトラッカー。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note アロケータの実装詳細と独立して、サブシステム単位の使用傾向を確認できるようにする。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Allocators/Allocator.hpp"

#include <cstddef>
#include <utility>

namespace fbzz::core {

/// @brief タグごとの累計確保量・現在使用量・ピークを記録する。
/// @note 実メモリの確保は行わず、RecordAllocation/RecordFree で統計と未解放リストを更新する。
class MemoryTracker {
public:
    static constexpr std::size_t MAX_TRACKED_ALLOCATIONS = 4096; ///< 台帳に同時に保持できる個別確保の件数。

    MemoryTracker() = default;

    /// @brief 用途別統計と未解放台帳をすべて消し、ID の採番も 1 へ戻す。
    FBZZ_CORE_API void Reset();
    /// @brief 用途別統計だけに確保を加算する。個別の台帳には載せない。
    /// @param[in] tag 加算先の用途。範囲外なら UNKNOWN として扱う。
    /// @param[in] size 確保したバイト数。
    FBZZ_CORE_API void RecordAllocation(MemoryTag tag, std::size_t size);
    /// @brief 用途別統計だけから解放を差し引く。使用量は 0 未満にならない。
    /// @param[in] tag 差し引き先の用途。
    /// @param[in] size 解放したバイト数。
    FBZZ_CORE_API void RecordFree(MemoryTag tag, std::size_t size);
    /// @brief 個別の確保を台帳へ載せ、用途別統計にも加算する。
    /// @param[in] info 記録する確保。pointer が非 null で size が 0 でないこと。
    /// @return 台帳へ載せられたら true。同じ pointer が登録済み、引数が不正、または台帳が満杯なら false。
    /// @note 台帳が満杯の場合も用途別統計には加算し、取りこぼし件数を数える。
    [[nodiscard]] FBZZ_CORE_API bool RecordAllocation(const AllocationInfo& info);
    /// @brief 台帳から確保を外し、用途別統計から差し引く。
    /// @param[in] ptr 解放する確保の先頭。
    /// @return 台帳で見つかり外せたら true。未登録なら false。
    [[nodiscard]] FBZZ_CORE_API bool RecordFree(void* ptr);

    /// @brief 指定した用途の統計を返す。
    /// @param[in] tag 取得する用途。
    [[nodiscard]] FBZZ_CORE_API MemoryStats GetStats(MemoryTag tag) const;
    /// @brief 全用途の統計を合算して返す。ピークは各用途のピークの合計になる。
    [[nodiscard]] FBZZ_CORE_API MemoryStats GetTotalStats() const;
    /// @brief 用途の表示名を返す。
    /// @param[in] tag 名前を引く用途。範囲外なら UNKNOWN の名前。
    /// @return 静的に確保された文字列。
    [[nodiscard]] FBZZ_CORE_API const char* GetTagName(MemoryTag tag) const;
    [[nodiscard]] std::size_t GetActiveAllocationCount() const { return m_activeAllocationCount; }
    [[nodiscard]] std::size_t GetDroppedAllocationCount() const { return m_droppedAllocationCount; }
    [[nodiscard]] std::size_t GetLeakCount() const { return m_activeAllocationCount; }
    [[nodiscard]] const AllocationInfo* GetActiveAllocations() const { return m_allocations; }
    /// @brief 未解放の確保を台帳の並び順で leakIndex 番目まで数えて返す。
    /// @param[in] leakIndex 0 から数えた未解放の番号。
    /// @return 該当する確保。範囲外なら nullptr。
    [[nodiscard]] FBZZ_CORE_API const AllocationInfo* GetLeak(std::size_t leakIndex) const;
    [[nodiscard]] std::size_t GetMaxTrackedAllocationCount() const { return MAX_TRACKED_ALLOCATIONS; }

private:
    static constexpr std::size_t TAG_COUNT = static_cast<std::size_t>(MemoryTag::COUNT); ///< 用途別の統計配列に確保する要素数。

    /// @brief 用途を統計配列の添字へ変換する。範囲外は UNKNOWN の添字。
    /// @param[in] ptr 探す確保のアドレス。
    /// @param[in] tag 変換する用途。
    [[nodiscard]] FBZZ_CORE_API std::size_t ToIndex(MemoryTag tag) const;
    /// @brief 生存中の台帳から ptr に一致する確保を線形探索する。見つからなければ nullptr。
    [[nodiscard]] FBZZ_CORE_API AllocationInfo* FindAllocation(void* ptr);
    [[nodiscard]] FBZZ_CORE_API const AllocationInfo* FindAllocation(void* ptr) const;

    MemoryStats m_stats[TAG_COUNT] = {}; ///< MemoryTag の値で引く用途別の確保統計。
    AllocationInfo m_allocations[MAX_TRACKED_ALLOCATIONS] = {}; ///< 未解放の個別確保と再利用可能な空き枠を持つ台帳。
    std::size_t m_activeAllocationCount = 0; ///< 台帳に記録した未解放の確保件数。
    std::size_t m_droppedAllocationCount = 0; ///< 容量不足で台帳に記録できなかった確保の累計件数。
    std::uint64_t m_nextAllocationId = 1; ///< 次に台帳へ登録する確保に割り当てる ID。
};

/// @brief allocator から T を構築し、MemoryTracker に呼び出し元を記録する。
/// @param[in,out] allocator 領域を確保するアロケータ。
/// @param[in,out] tracker 確保を記録する追跡器。
/// @param[in] tag 用途の分類。
/// @param[in] allocatorName 記録に残すアロケータ名。
/// @param[in] file 呼び出し元のファイル名。
/// @param[in] line 呼び出し元の行番号。
/// @param[in] args T のコンストラクタへ転送する引数。
/// @return 構築した T。確保に失敗したら nullptr。
/// @note 個別台帳が満杯・重複で記録できなくても T は返す。記録漏れは MemoryTracker の取りこぼし件数に残る。
/// @note リーク検出では「何バイト残ったか」だけでなく、生成位置と用途タグが必要になる。
template <class T, class... Args>
[[nodiscard]] T* CreateTrackedObject(Allocator& allocator,
                                     MemoryTracker& tracker,
                                     MemoryTag tag,
                                     const char* allocatorName,
                                     const char* file,
                                     int line,
                                     Args&&... args)
{
    T* object = CreateObject<T>(allocator, std::forward<Args>(args)...);
    if (object == nullptr) {
        return nullptr;
    }

    AllocationInfo info;
    info.pointer = object;
    info.size = sizeof(T);
    info.alignment = alignof(T);
    info.tag = tag;
    info.allocatorName = allocatorName;
    info.file = file;
    info.line = line;
    // 台帳が満杯でも確保自体は成功している。用途別統計には加算済みで、取りこぼしは GetDroppedAllocationCount で数えるため、
    // 構築済みの object を捨てずに返す。戻り値 false は「台帳に個別記録できなかった」だけを意味する。
    static_cast<void>(tracker.RecordAllocation(info));
    return object;
}

/// @brief T を破棄し、MemoryTracker の未解放台帳から削除する。
/// @param[in,out] allocator 領域を返す先のアロケータ。
/// @param[in,out] tracker 確保の記録を外す追跡器。
/// @param[in] ptr 破棄する T。nullptr なら何もしない。
/// @note RecordFree が失敗しても、所有アロケータへは必ず Free を転送して実メモリの状態を戻す。
template <class T>
void DestroyTrackedObject(Allocator& allocator, MemoryTracker& tracker, T* ptr)
{
    if (ptr == nullptr) {
        return;
    }

    tracker.RecordFree(ptr);
    DestroyObject(allocator, ptr);
}

} // namespace fbzz::core

#define FBZZ_CREATE_TRACKED(allocator, tracker, tag, allocatorName, type, ...) \
    ::fbzz::core::CreateTrackedObject<type>(allocator, tracker, tag, allocatorName, __FILE__, __LINE__ __VA_OPT__(,) __VA_ARGS__)

#define FBZZ_DESTROY_TRACKED(allocator, tracker, ptr) \
    ::fbzz::core::DestroyTrackedObject(allocator, tracker, ptr)
