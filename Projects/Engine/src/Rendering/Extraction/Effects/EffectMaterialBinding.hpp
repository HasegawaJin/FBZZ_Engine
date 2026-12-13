/// @file    EffectMaterialBinding.hpp
/// @brief   エフェクトの .mat を描画用シェーダー・定数・テクスチャへ展開する。
/// @author  Hasegawa Jin
/// @date    2026-11-27
#pragma once

#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Material/MaterialParamBinding.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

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
    material.shader = resources.Shaders().LoadForScene(authoring.shaderPath);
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

/// @brief 要素ごとのテクスチャ・数値の上書きを DrawCall へ適用する。上書きが無ければ何もしない。
/// @param[in] resources 定数バッファとテクスチャの管理者。
/// @param[in,out] binding material・descriptor・overrideConstants・overrideScratch を持つ材質の束縛。
/// @param[in] textureOverrides テクスチャスロット名からアセット参照への上書き表。
/// @param[in] paramOverrides 材質パラメーター名から数値列への上書き表。
/// @param[in,out] drawCall 上書きを書き込む DrawCall。
/// @note 共有側の paramData は触らない。触ると同じ .mat を使う他の要素へ波及する。
template <typename Binding>
void ApplyMaterialOverrides(renderer::ResourceManager& resources, Binding& binding,
    const std::unordered_map<std::string, std::string>& textureOverrides,
    const std::unordered_map<std::string, std::vector<float>>& paramOverrides, renderer::DrawCall& drawCall)
{
    if (!textureOverrides.empty()) {
        const auto& slotNames = asset::kMaterialTextureSlotNames;
        for (size_t slot = 0; slot < slotNames.size() && slot < drawCall.textures.size(); ++slot) {
            const auto it = textureOverrides.find(slotNames[slot]);
            if (it == textureOverrides.end() || it->second.empty()) {
                continue;
            }
            if (const auto texture = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, it->second);
                texture.IsValid()) {
                drawCall.textures[slot] = texture;
            }
        }
    }

    if (paramOverrides.empty() || !binding.overrideConstants.IsValid()
        || binding.overrideScratch.size() != binding.material.paramData.size()) {
        return;
    }
    std::memcpy(binding.overrideScratch.data(), binding.material.paramData.data(), binding.material.paramData.size());
    asset::ApplyMaterialParamOverrides(paramOverrides, binding.descriptor, binding.overrideScratch);
    resources.Update(binding.overrideConstants, binding.overrideScratch.data(),
                     static_cast<uint32_t>(binding.overrideScratch.size()));
    drawCall.constantBuffers[renderer::cb::MATERIAL] = binding.overrideConstants;
}

/// @brief 軌跡の .mat から albedo テクスチャを解決して trail.texture へ入れる。Trail と MeshTrail が共有する。
/// @param[in,out] trail texture・materialPath・loadedMaterialPath・loadedTexturePath を持つ軌跡コンポーネント。
/// @param[in] resources テクスチャの管理者。
/// @return .mat を読めたときはその doubleSided。materialPath が空か読めなければ nullopt。
/// @note materialPath が空のときは共有の白 1 枚を借りる。実体ごとに作ると、その実体が畳まれたぶんだけ GPU に残る。
template <typename TrailT>
std::optional<bool> ResolveTrailMaterialTexture(TrailT& trail, renderer::ResourceManager& resources)
{
    trail.texture = resources.Textures().GetWhite();
    if (trail.materialPath.empty()) {
        trail.loadedTexturePath.clear();
        return std::nullopt;
    }
    if (trail.loadedMaterialPath != trail.materialPath) {
        trail.loadedMaterialPath = trail.materialPath;
        trail.loadedTexturePath.clear();
    }
    const auto materialHandle = asset::AssetManager::Load<asset::MaterialAsset>(trail.materialPath);
    const auto snapshot = asset::ReadMaterialAuthoring(materialHandle);
    if (!snapshot) {
        return std::nullopt;
    }
    const auto& authoring = snapshot->Data();
    const auto it = authoring.textures.find("albedo");
    const std::string albedoPath = it != authoring.textures.end() ? it->second : std::string{};
    if (!albedoPath.empty()) {
        trail.texture = asset::StreamedTextureResolver::Engine().ResolveGpu(resources, albedoPath);
    }
    trail.loadedTexturePath = albedoPath;
    return authoring.doubleSided;
}

} // namespace fbzz::scene
