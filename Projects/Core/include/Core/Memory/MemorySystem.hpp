/// @file    MemorySystem.hpp
/// @brief   エンジン全体で共有するメモリ管理の入口。
/// @author  Hasegawa Jin
/// @date    2026-06-01
/// @note フレーム用アロケータとメモリ統計を束ね、Application など所有者から明示的に初期化する。
#pragma once
#include <Core/Api.hpp>

#include "Core/Memory/Allocators/FrameAllocator.hpp"
#include "Core/Memory/Diagnostics/MemoryTracker.hpp"

namespace fbzz::core {

/// @brief メモリ関連サービスをまとめる所有型システム。
/// @note グローバル変数を増やさず、上位の Application が寿命を管理できる形で導入する。
class MemorySystem {
public:
    MemorySystem() = default;
    FBZZ_CORE_API ~MemorySystem();

    MemorySystem(const MemorySystem&)            = delete;
    MemorySystem& operator=(const MemorySystem&) = delete;

    FBZZ_CORE_API MemorySystem(MemorySystem&& other) noexcept;
    FBZZ_CORE_API MemorySystem& operator=(MemorySystem&& other) noexcept;

    /// @brief フレーム一時領域を確保し、追跡台帳を空にして使用可能にする。
    /// @param[in] frameAllocatorCapacity フレーム一時領域の総バイト数。
    /// @return 領域を確保できたら true。失敗時は未初期化のまま。
    [[nodiscard]] FBZZ_CORE_API bool Initialize(std::size_t frameAllocatorCapacity);
    /// @brief 未解放の確保が残っていないことを確認してから、領域と台帳を破棄する。
    /// @note 未解放が残っていると Debug では assert で止まる。
    FBZZ_CORE_API void Shutdown();

    /// @brief フレーム一時領域のフレーム番号を進める。未初期化では何もしない。
    FBZZ_CORE_API void BeginFrame();
    /// @brief フレーム一時領域をまとめて再利用可能にする。未初期化では何もしない。
    FBZZ_CORE_API void EndFrame();
    /// @brief 台帳に未解放の確保が残っているかを返す。
    [[nodiscard]] FBZZ_CORE_API bool HasLeaks() const;
    /// @brief 台帳に残っている未解放の確保件数を返す。
    [[nodiscard]] FBZZ_CORE_API std::size_t GetLeakCount() const;

    [[nodiscard]] FrameAllocator& GetFrameAllocator() { return m_frameAllocator; }
    [[nodiscard]] const FrameAllocator& GetFrameAllocator() const { return m_frameAllocator; }
    [[nodiscard]] MemoryTracker& GetTracker() { return m_tracker; }
    [[nodiscard]] const MemoryTracker& GetTracker() const { return m_tracker; }
    [[nodiscard]] bool IsInitialized() const { return m_isInitialized; }

private:
    FrameAllocator m_frameAllocator; ///< このシステムが所有するフレーム一時領域。
    MemoryTracker m_tracker; ///< 用途別の集計と未解放の確保を記録する台帳。
    bool m_isInitialized = false; ///< フレーム一時領域の初期化が完了した場合に true。
};

} // namespace fbzz::core
