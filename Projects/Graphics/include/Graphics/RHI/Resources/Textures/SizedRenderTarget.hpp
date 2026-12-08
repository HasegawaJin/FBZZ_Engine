/// @file    SizedRenderTarget.hpp
/// @brief   寸法に合わせて作り直すレンダーターゲットの保持者。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cstdint>

namespace fbzz::renderer {

/// @brief 寸法に合わせて作り直すレンダーターゲット。
/// @note 「今の寸法を覚える」「変わったら *前のを返してから* 作り直す」の 2 つは、オフスクリーン RT を持つ
/// @note       パスすべてで同じ形になる。各所で静的変数を並べて書くと 1 か所でも «返す» を書き落とし、
/// @note       寸法が動くたびに RT が丸ごと GPU に残る漏れが起こるため、書き落としようのない形へ寄せる。
/// @note Reset をまたいだ作り直しは持ち主の仕事。持ち主 (IGpuResourceOwner) は自分の ReleaseResources から
/// @note       Release(resources) を呼ぶこと。Release 後の Ensure は作り直しから始まる。世代は見ない。
/// @note 使い方は毎フレーム `Ensure(...)` を呼ぶだけ。寸法が同じなら何もしない。
/// @note ハンドルへ暗黙変換できるので、描画側 (SetRenderTarget / GetDepthTexture) はそのまま渡せる。
/// @see Docs/design/graphics-library.md 6.1.1 GPU 資源の寿命（持ち主が作成と解放を持つ）
class SizedRenderTarget {
public:
    /// @param[in] colorCount 0 = 深度のみ。
    /// @return 今回作り直したら true (中身は未定義になるので、キャッシュを持つ側は捨てること)。
    /// @note where は既定のまま渡すこと。RT の発生位置が «この Ensure» ではなく
    /// @note       «どのパスが持っている RT か» として記録される (理由は Where を参照)。
    FBZZ_GRAPHICS_API bool Ensure(ResourceManager& resources, uint32_t width, uint32_t height, uint32_t colorCount = 1,
                Where where = Where::current());
    /// @brief 形式・深度の有無・深度の向きまで指定する版。desc が変わっても作り直す。
    FBZZ_GRAPHICS_API bool Ensure(ResourceManager& resources, uint32_t width, uint32_t height, const RenderTargetDesc& desc,
                Where where = Where::current());
    /// @note 明示的に返す。以後の Ensure は作り直しから始まる。
    FBZZ_GRAPHICS_API void Release(ResourceManager& resources);

    /// @brief 保持している描画先のハンドルを返す。
    [[nodiscard]] ResourceHandle<RenderTargetTag> Handle() const { return m_handle; }
    operator ResourceHandle<RenderTargetTag>() const { return m_handle; }
    /// @brief ハンドルが有効かを返す。
    [[nodiscard]] bool     IsValid() const { return m_handle.IsValid(); }
    /// @brief 描画先の幅 [px] を返す。
    [[nodiscard]] uint32_t Width()   const { return m_width; }
    /// @brief 描画先の高さ [px] を返す。
    [[nodiscard]] uint32_t Height()  const { return m_height; }

private:
    ResourceHandle<RenderTargetTag> m_handle; ///< 今のレンダーターゲット。空なら未作成。
    uint32_t m_width      = 0; ///< 今のレンダーターゲットの幅。
    uint32_t m_height     = 0; ///< 今のレンダーターゲットの高さ。
    RenderTargetDesc m_desc{}; ///< 今のレンダーターゲットの形式・深度の指定。
};

} // namespace fbzz::renderer
