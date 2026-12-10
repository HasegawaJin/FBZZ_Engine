/// @file    IShaderFactory.hpp
/// @brief   シェーダーの生成と、ホットリロード前の準備を表すインターフェース。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note IRenderer を資源の種類ごとに分けた 1 つ。生成の入口 (CreateNativeShader・PrepareShaderReload) は ShaderLibrary だけが呼べるよう非公開にしてある。
#pragma once
#include "Graphics/RHI/Shaders/IShader.hpp"
#include <memory>
#include <string>

namespace fbzz::renderer {

class IShaderFactory {
public:
    virtual ~IShaderFactory() = default;

private:
    /// @note 生成の入口は、実体を作って登録簿へ載せる ShaderLibrary だけが呼べる。
    friend class ShaderLibrary;
    friend class ThreadedRendererResources;
    friend struct RendererInterfaceProbe; ///< 表の各行がこのインターフェースの宣言であることを確かめるテスト用。

    virtual std::unique_ptr<IShader> CreateNativeShader(const std::string& path) = 0;
    /// @note 旧シェーダーの破棄前に GPU 使用と依存キャッシュを解消する。安全に切り替えられなければ false。
    virtual bool PrepareShaderReload() { return true; }
};

} // namespace fbzz::renderer
