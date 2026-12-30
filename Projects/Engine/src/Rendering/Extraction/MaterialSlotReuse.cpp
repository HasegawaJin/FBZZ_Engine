/// @file    MaterialSlotReuse.cpp
/// @brief   前のフレームから変わっていない材質スロットの束縛を、同期し直さずに使い回す。
/// @author  Hasegawa Jin
/// @date    2026-12-26
#include "MaterialSlotCache.hpp"
#include "MaterialSlotSync.hpp"
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace fbzz::scene {

namespace {

using material_detail::EffectiveMaterialCache;
using material_detail::ResolvedSlotBindings;

/// @brief テクスチャのバインドレス番号。実体が無ければ無効な番号。
uint32_t BindlessIndexOf(renderer::ResourceManager& resources, renderer::ResourceHandle<renderer::TextureTag> texture)
{
    const auto* object = resources.Get(texture);
    return object ? object->GetBindlessIndex() : renderer::INVALID_BINDLESS_INDEX;
}

/// @brief 定数の中身を決める設定が、束縛を覚えたときから変わっていないか。
/// @note 原本は番地で比べる。束縛が原本を所有しているので、同じ番地が別の原本に使い回されることはない。
bool SettingsUnchanged(const MaterialComponent& component, const MaterialSlot& slot, const ResolvedSlotBindings& bindings,
    bool skinned)
{
    const auto& source = *bindings.source;
    const bool drawn = component.enabled && slot.visible;
    if (!drawn || source.skinned != skinned || !slot.runtimeTextureOverrides.empty()) {
        return false;
    }
    if (slot.BorrowAuthoring() != source.slot || slot.GetMaterialAsset() != source.assetHandle) {
        return false;
    }
    const auto* material = asset::AssetManager::Get<asset::MaterialAsset>(source.assetHandle);
    return material && material->BorrowAuthoring() == source.asset;
}

/// @brief 束縛が指すシェーダーと定数バッファが、覚えたときのまま使えるか。
bool ResourcesUnchanged(const MaterialSlot& slot, const ResolvedSlotBindings& bindings, renderer::ResourceManager& resources)
{
    // 定数バッファはスロットの材質が持つ。材質ごと差し替えられていたら、覚えた中身はもう無い。
    const bool ownsBuffer = slot.material && slot.material->paramsBuffer == bindings.paramsBuffer;
    return ownsBuffer && resources.IsLive(bindings.paramsBuffer)
        && material_detail::EffectiveMaterialLayoutCurrent(*bindings.source, resources);
}

/// @brief スロットを引き直し、覚えている束縛がいまも正しいかを確かめる。
bool IsSlotUnchanged(const MaterialComponent& component, size_t slotIndex, const std::shared_ptr<const ResolvedSlotBindings>& bindings,
    renderer::ResourceManager& resources, bool skinned)
{
    const auto& slot = component.SlotAt(slotIndex);
    return EffectiveMaterialCache::Bindings(slot) == bindings && SettingsUnchanged(component, slot, *bindings, skinned)
        && ResourcesUnchanged(slot, *bindings, resources);
}

/// @brief 材質のテクスチャを今回の大きさで要求し、覚えているものと同じ実体が返るかを確かめる。
/// @note 要求は使い回すときも毎回出す。テクスチャを残しておく期限と画質は、この要求で決まる。
bool RequestUnchangedTextures(const ResolvedSlotBindings& bindings, renderer::ResourceManager& resources, float screenPixels)
{
    const auto& source = *bindings.source;
    const float requestPixels = material_detail::TextureRequestPixels(screenPixels, bindings.textureCoverage);
    auto& resolver = asset::StreamedTextureResolver::Engine();
    for (size_t i = 0; i < source.texturePaths.size(); ++i) {
        if (source.texturePaths[i].empty()) {
            continue;
        }

        const asset::TextureReferenceKey reference(source.texturePaths[i], source.textureHashes[i]);
        const auto texture = resolver.ResolveGpu(resources, reference, requestPixels);
        // 読み込みが終わるとハンドルが変わる。中身だけを差し替えたときは、番号が変わる。
        if (texture != bindings.textures[i] || BindlessIndexOf(resources, texture) != bindings.bindlessIndices[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

bool CopyUnchangedSlotMaterial(MaterialComponent& mc, size_t slotIndex, renderer::ResourceManager& resources,
    bool skinned, float screenPixels, renderer::RenderMaterial& output)
{
    // テクスチャの読み込みは、ほかの処理を呼び戻すことがある。その間に忘れられても読めるよう、束縛を所有しておく。
    const auto bindings = EffectiveMaterialCache::Bindings(mc.SlotAt(slotIndex));
    if (!bindings || !IsSlotUnchanged(mc, slotIndex, bindings, resources, skinned)) {
        return false;
    }

    // 呼び戻された処理がスロットを編集・移動していないことを、要求の後でもう一度確かめる。
    if (!RequestUnchangedTextures(*bindings, resources, screenPixels)
        || !IsSlotUnchanged(mc, slotIndex, bindings, resources, skinned)) {
        return false;
    }

    output.valid = true;
    output.shader = bindings->source->shader;
    output.shaderCapabilities = bindings->shaderCapabilities;
    output.capabilities.gbufferEquivalentShader = bindings->shaderCapabilities.SupportsGBuffer();
    output.paramsBuffer = bindings->paramsBuffer;
    output.textures = bindings->textures;
    output.gbufferParams = bindings->gbufferParams;
    output.directGBufferParams = bindings->directGBufferParams;
    return true;
}

void RememberSlotMaterial(MaterialComponent& mc, size_t slotIndex, renderer::ResourceManager& resources,
    const renderer::Material* synchronized, const renderer::RenderMaterial& output)
{
    // 代わりに使うエラー材質は、スロットの材質ではない。直ったらすぐ切り替わるよう、覚えずに毎回同期する。
    auto& slot = mc.SlotAt(slotIndex);
    if (!output.valid || !synchronized || synchronized != slot.material.get()) {
        return;
    }
    auto& cache = EffectiveMaterialCache::RenderCache(slot);
    if (!cache.uploaded || !resources.IsLive(output.paramsBuffer)) {
        return;
    }

    ResolvedSlotBindings bindings;
    bindings.source = cache.uploaded;
    bindings.paramsBuffer = output.paramsBuffer;
    bindings.textures = output.textures;
    for (size_t i = 0; i < bindings.textures.size(); ++i) {
        bindings.bindlessIndices[i] = BindlessIndexOf(resources, bindings.textures[i]);
    }
    bindings.textureCoverage = material_detail::MeasureTextureCoverage(*bindings.source->descriptor, bindings.source->bytes);
    bindings.shaderCapabilities = output.shaderCapabilities;
    bindings.gbufferParams = output.gbufferParams;
    bindings.directGBufferParams = output.directGBufferParams;
    cache.bindings = std::make_shared<const ResolvedSlotBindings>(std::move(bindings));
}

} // namespace fbzz::scene
