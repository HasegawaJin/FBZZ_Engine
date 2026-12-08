/// @file    IShader.hpp
/// @brief   Shader の抽象インターフェース。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note HLSL コンパイル済みオブジェクトなどの具体表現を隠す。
/// @note Renderer は DrawCall のシェーダーハンドルを ResourceManager で解決して使う。
#pragma once
#include "ShaderDescriptor.hpp"
#include <memory>
#include <string>

namespace fbzz::renderer
{

    class IShader
    {
    public:
        virtual ~IShader() = default;

        /// @brief シェーダーのパスを返す。
        virtual const std::string&      GetPath()       const = 0;
        /// @brief 定数バッファなどの記述を返す。
        virtual const ShaderDescriptor& GetDescriptor() const = 0;
        /// @return GetDescriptor() と同じ不変の記述子の共有所有権。共有できない実装では空を返す。
        /// @note 公開済みの記述子は変更せず、レイアウトを変更するときは新しい記述子を公開する。
        [[nodiscard]] virtual std::shared_ptr<const ShaderDescriptor> ShareDescriptor() const { return {}; }
        /// @return Mesh Shader を持たない既存 shader の既定値は false。
        virtual bool IsMeshShader() const { return false; }
    };

} // namespace fbzz::renderer
