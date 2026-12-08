/// @file    RenderCustomPostInput.hpp
/// @brief   カスタムポスト処理の解決済み入力。
/// @author  Hasegawa Jin
/// @date    2026-09-21
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <array>
#include <vector>
namespace fbzz::renderer {
struct RenderCustomPostInput {
    ResourceHandle<ShaderTag> shader;  ///< カスタム効果のシェーダー。
    ResourceHandle<ConstantBufferTag> paramsBuffer;  ///< パラメーターの定数バッファ。
    std::array<ResourceHandle<TextureTag>, 5> textures{};  ///< シェーダーへ渡すテクスチャ (最大 5 枚)。
    std::vector<uint8_t> parameters;  ///< 定数バッファへ書くパラメーターのバイト列。
    BlendMode blendMode = BlendMode::OPAQUE_BLEND;  ///< 出力の合成方法。
    /// @brief シェーダーが設定されているかを返す。
    bool IsValid() const { return shader.IsValid(); }
};
}
