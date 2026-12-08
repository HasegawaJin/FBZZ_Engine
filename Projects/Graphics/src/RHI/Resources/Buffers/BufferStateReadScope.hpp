/// @file    BufferStateReadScope.hpp
/// @brief   Graphics 内部の読取り可能状態の検証。
/// @author  Hasegawa Jin
/// @date    2026-10-16
#pragma once
#include <Graphics/RHI/Resources/Buffers/BufferReadScope.hpp>
namespace fbzz::renderer::buffer_state_detail {
/// @note 未登録・実行中・入れ子の producer は再利用可能な境界を持たない。
[[nodiscard]] FBZZ_GRAPHICS_API bool TryObserveIdleReadBoundary(IRenderContext& renderer, uint64_t& submission, uint64_t& revision);

/// @note ResourceManager が登録済みの定数・構造化バッファー更新だけに付ける。記録時に一度消費する。
class BufferStatePreservingTransferScope final {
public:
    explicit BufferStatePreservingTransferScope(IRenderer& renderer) noexcept;
    ~BufferStatePreservingTransferScope();
    BufferStatePreservingTransferScope(const BufferStatePreservingTransferScope&) = delete;
    BufferStatePreservingTransferScope& operator=(const BufferStatePreservingTransferScope&) = delete;
private:
    IRenderer* m_previous; ///< 外側の記録に復元する分類。
};

/// @note 完了前のコマンドが頂点バッファーに触れない間だけ、実値を保護して読む。
[[nodiscard]] bool TryWithStableBufferStates(IRenderContext& renderer, void (*read)(void*), void* context);
} // namespace fbzz::renderer::buffer_state_detail
