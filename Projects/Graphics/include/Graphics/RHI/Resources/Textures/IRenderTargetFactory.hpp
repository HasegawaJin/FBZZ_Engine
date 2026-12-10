/// @file    IRenderTargetFactory.hpp
/// @brief   描画先 (通常・キューブマップ) の生成を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNative*) は RenderTargetStore だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/Resources/Textures/IRenderTarget.hpp"
#include <cstdint>
#include <memory>

namespace fbzz::renderer {

class IRenderTargetFactory {
public:
    virtual ~IRenderTargetFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる RenderTargetStore だけが呼べる。
    friend class RenderTargetStore;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IRenderTarget> CreateNativeRenderTarget(uint32_t width, uint32_t height,
                                                                    const RenderTargetDesc& desc) = 0;
    /// @note 6 面キューブマップ描画先。未対応バックエンドは nullptr を返してよい。
    virtual std::unique_ptr<IRenderTarget> CreateNativeCubemapRenderTarget(uint32_t, uint32_t) { return nullptr; }
};

} // namespace fbzz::renderer
