/// @file    IRendererInfo.hpp
/// @brief   描画バックエンドの名前・画面寸法・能力を読み取り専用で返すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を 5 つに分けた 1 つ。状態を変えず、描画スレッドを待たずに答えられる問い合わせだけを置く。
#pragma once
#include "Graphics/RHI/Platform/GraphicsCapabilities.hpp"
#include <cstdint>

namespace fbzz::renderer {

class IRendererInfo {
public:
    virtual ~IRendererInfo() = default;

    /// @note アクティブな描画バックエンドの表示名。
    /// @note ウィンドウタイトル等の UI 表示用。上位が具象型へダウンキャストしないための情報提供 API。
    virtual const char* GetBackendName() const { return "Unknown"; }

    /// @brief ExecuteIndirect による描画を実行できるか。
    /// @return 未対応バックエンドの既定値は false。
    virtual bool SupportsIndirectDraw() const { return false; }
    /// @brief Mesh Shader による描画を実行できるか。
    /// @return 未対応バックエンドの既定値は false。
    virtual bool SupportsMeshShaders() const { return false; }

    /// @brief 描画先の幅 [px] を返す。
    virtual uint32_t GetWidth() const = 0;
    /// @brief 描画先の高さ [px] を返す。
    virtual uint32_t GetHeight() const = 0;

    /// @note Present の垂直同期の設定値。設定は IRenderFrameControl::SetVSync で行う。
    [[nodiscard]] virtual bool GetVSync() const { return false; }

    /// @note 実機の能力だけを返す。描画パスと GPU 資源の可用性は呼び出し側で解決する。
    [[nodiscard]] virtual GraphicsCapabilities GetCapabilities() const { return {}; }

    /// @note 非同期ラッパー内部の再入判定。通常 backend は呼び出し元を実行スレッドとして扱う。
    [[nodiscard]] virtual bool IsRenderThread() const { return true; }
};

} // namespace fbzz::renderer
