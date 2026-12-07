/// @file    EffectMaterialBinding.hpp
/// @brief   エフェクトの .mat を描画用シェーダー・定数・テクスチャへ展開する。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>

namespace fbzz::scene {

/// @brief 解決済みの .mat をエフェクト用の GPU 材質に反映する。
/// @param[in] resources シェーダー、テクスチャ、定数バッファの管理者。
/// @param[in] authoring 描画パスの用途とシェーダーパスを検証済みの材質設定。
/// @param[in,out] material 再利用する材質。失敗時はシェーダーパスとハンドルだけを更新する。
/// @param[out] descriptor 解決時点のシェーダー記述子のコピー。ロード失敗時は変更しない。
/// @return シェーダーがロードでき、材質の定数とテクスチャをセットした場合は true。
[[nodiscard]] inline bool BindEffectMaterial(renderer::ResourceManager& resources,
    const asset::MaterialAssetAuthoring& authoring, renderer::Material& material,
    renderer::ShaderDescriptor& descriptor)
{
    material.shaderPath = authoring.shaderPath;
    material.shader = resources.Shaders().Load(authoring.shaderPath);
    if (!material.shader.IsValid()) {
        return false;
    }

    // ホットリロード後も、この転送に使った記述子を値として参照できるようにする。
    descriptor = {};
    if (const auto* shader = resources.Get(material.shader)) {
        descriptor = shader->GetDescriptor();
    }

    material.paramData.assign(descriptor.cbufferSize, 0u);
    if (descriptor.IsValid()) {
        asset::InitDefaultMaterialParams(descriptor, material.paramData);
        asset::ApplyMaterialAssetParams(authoring, descriptor, material.paramData);
    }

    // .mat のスロット順を GPU 材質に反映し、空欄は未束縛にする。
    const auto texturePaths = asset::ResolveMaterialTexturePaths(authoring);
    material.textures.resize(texturePaths.size());
    for (size_t textureSlot = 0; textureSlot < texturePaths.size(); ++textureSlot) {
        auto& texture = material.textures[textureSlot];
        texture = {};
        if (!texturePaths[textureSlot].empty()) {
            texture = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, texturePaths[textureSlot]);
        }
    }

    material.Init(resources, descriptor.cbufferSize);
    material.Upload(resources, descriptor);
    return true;
}

} // namespace fbzz::scene
