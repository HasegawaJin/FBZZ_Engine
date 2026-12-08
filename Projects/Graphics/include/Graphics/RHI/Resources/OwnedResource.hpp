/// @file    OwnedResource.hpp
/// @brief   作成元へ返却する GPU 資源の move 専用所有ハンドル。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <utility>

namespace fbzz::renderer {
/// @note 終了済みの所有者と失効済みの世代には何もしない。資源管理スレッドで呼ぶ。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<TextureTag> handle);
/// @brief 所有しているバッファをレジストリへ返却する。
/// @param[in] handle 返却するハンドル。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<BufferTag> handle);
/// @brief 所有している定数バッファをレジストリへ返却する。
/// @param[in] handle 返却するハンドル。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<ConstantBufferTag> handle);
/// @brief 所有している構造化バッファをレジストリへ返却する。
/// @param[in] handle 返却するハンドル。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<StructuredBufferTag> handle);
/// @brief 所有しているレンダーターゲットをレジストリへ返却する。
/// @param[in] handle 返却するハンドル。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<RenderTargetTag> handle);
/// @brief 所有しているパイプライン状態をレジストリへ返却する。
/// @param[in] handle 返却するハンドル。
FBZZ_GRAPHICS_API void ReleaseOwnedResource(ResourceHandle<PipelineStateTag> handle);

/// @note Create 系の単独所有結果だけを受け取る。Load 系の共有キャッシュとプール借用品には使わない。
template<class Tag>
class OwnedResource {
public:
    OwnedResource() = default;
    /// @brief ハンドルの所有権を引き受ける。
    /// @param[in] handle 所有するハンドル。
    OwnedResource(ResourceHandle<Tag> handle) : m_handle(handle) {}
    /// @brief 所有しているハンドルを返却する。
    ~OwnedResource() { Reset(); }
    OwnedResource(const OwnedResource&) = delete;
    OwnedResource& operator=(const OwnedResource&) = delete;
    /// @brief 所有権を移し取る。
    /// @param[in,out] other 移動元。ハンドルは無効になる。
    OwnedResource(OwnedResource&& other) noexcept : m_handle(std::exchange(other.m_handle, {})) {}
    /// @brief 保持中のハンドルを返却してから所有権を移し取る。
    /// @param[in,out] other 移動元。ハンドルは無効になる。
    OwnedResource& operator=(OwnedResource&& other) noexcept
    {
        if (this != &other) {
            Reset();
            m_handle = std::exchange(other.m_handle, {});
        }
        return *this;
    }
    /// @note 戻り値と暗黙変換は非所有参照。所有権は移さない。
    [[nodiscard]] ResourceHandle<Tag> Get() const { return m_handle; }
    /// @note 所有権を呼出し側へ渡す。以後この owner からは返却しない。
    [[nodiscard]] ResourceHandle<Tag> Release() { return std::exchange(m_handle, {}); }
    operator ResourceHandle<Tag>() const { return Get(); }
    /// @brief 所有しているハンドルが有効かを返す。
    [[nodiscard]] bool IsValid() const { return m_handle.IsValid(); }
    /// @brief 保持中のハンドルを返却し、別のハンドルへ差し替える。
    /// @param[in] replacement 新しく所有するハンドル。既定は無効なハンドル。
    void Reset(ResourceHandle<Tag> replacement = {})
    {
        if (m_handle == replacement) {
            return;
        }
        ReleaseOwnedResource(m_handle);
        m_handle = replacement;
    }
private:
    ResourceHandle<Tag> m_handle;  ///< 所有しているハンドル。
};
} // namespace fbzz::renderer
