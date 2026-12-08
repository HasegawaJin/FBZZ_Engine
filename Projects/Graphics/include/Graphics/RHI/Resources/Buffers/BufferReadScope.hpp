/// @file    BufferReadScope.hpp
/// @brief   同期バッファ読取りの境界を共有するスコープ。描画方式には依存しない。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/IRenderContext.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstdint>
#include <span>
namespace fbzz::renderer::buffer_state_detail {
/// @note Caller owns the manager and exact facade throughout this synchronous scope; nested scopes retain legacy drains.
/// @note Only the drain boundary is reused. Every read resolves current handles and native values, including writes through previously borrowed IBuffer pointers.
class BufferStateReadScope final {
public:
    /// @brief バッファの状態を読み出し用へ切り替えるスコープを開始する。
    /// @param[in,out] resources 対象の資源管理器。
    /// @param[in,out] expectedFacade 呼び出し元と一致すべきレンダーコンテキスト。
    FBZZ_GRAPHICS_API BufferStateReadScope(ResourceManager& resources, IRenderContext& expectedFacade) noexcept;
    /// @brief スコープを抜けて元の状態へ戻す。
    FBZZ_GRAPHICS_API ~BufferStateReadScope();
    /// @return True when returned native values have a current idle witness; false retains the ordinary full-drain result.
    FBZZ_GRAPHICS_API bool Read(std::span<const ResourceHandle<BufferTag>> handles, std::span<BufferResourceState> out);
    /// @return 解放と書き込みの順序を保ったまま現在値を読めた場合に true。待ち合わせは行わない。
    /// @note 再利用判定専用。ネイティブバッファーの借用や GPU 書き込みには通常の Read 境界が必要。
    [[nodiscard]] FBZZ_GRAPHICS_API bool TryReadStable(std::span<const ResourceHandle<BufferTag>> handles,
        std::span<BufferResourceState> out);
    /// @note Same native read position and borrowed-pointer contract as ResourceManager::Get; only a proven idle drain is omitted.
    [[nodiscard]] FBZZ_GRAPHICS_API IBuffer* Get(ResourceHandle<BufferTag> handle);
    /// @note This attests only to the drain boundary; it never proves that previously returned native values remain unchanged.
    [[nodiscard]] FBZZ_GRAPHICS_API bool HasCurrentReadBoundary() const;
    BufferStateReadScope(const BufferStateReadScope&) = delete;
    BufferStateReadScope& operator=(const BufferStateReadScope&) = delete;
private:
    friend class fbzz::renderer::BufferStore;
    FBZZ_GRAPHICS_API void CaptureReadBoundary();
    ResourceManager& m_resources;  ///< 対象の資源管理器。
    IRenderContext& m_facade;  ///< スコープを開始したレンダーコンテキスト。
    BufferStateReadScope* m_previous = nullptr;  ///< 1 つ外側のスコープ。
    ResourceEpoch m_epoch; ///< 読み取りの境界を取った時点の Manager と世代。
    uint64_t m_frame = 0; ///< 境界を取った時点のフレーム印。
    uint64_t m_submission = 0; ///< 境界を取った時点の投入番号。
    uint64_t m_revision = 0; ///< 境界を取った時点の改訂番号。
    bool m_armed = false;  ///< 有効なスコープとして開始済みか。
};
} // namespace fbzz::renderer::buffer_state_detail
