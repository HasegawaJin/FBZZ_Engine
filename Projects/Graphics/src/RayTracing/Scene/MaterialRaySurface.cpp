/// @file    MaterialRaySurface.cpp
/// @brief   Material と資源から、レイ追跡用の表面入力を解決する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RayTracing/Scene/MaterialRaySurface.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include "Graphics/Renderer/Materials/Material.hpp"
#include "Graphics/Renderer/Resources/ResourceManager.hpp"
#include "Graphics/Renderer/Shaders/IShader.hpp"
#include <cstring>

namespace fbzz::renderer {

SurfaceMaterialData ResolveRaySurface(const Material& material, const std::array<uint8_t, 96>& canonicalParams,
    bool standardPbr, uint32_t declaredTextureMask, bool unresolvedTexture, bool advancedLobes,
    ResourceManager& resources)
{
    const auto& textures = material.textures;
    auto params = canonicalParams;
    uint32_t mask = 0;
    std::memcpy(&mask, params.data() + 80, sizeof(mask));
    mask |= declaredTextureMask;
    // Ray hit materials use base UVs. The raster height map does not participate in ray texture validation.
    constexpr uint32_t PARALLAX_HEIGHT_SLOT = srv::PARALLAX_HEIGHT;
    constexpr uint32_t PARALLAX_HEIGHT_BIT = 1u << PARALLAX_HEIGHT_SLOT;
    const bool hasHeightSlot = (mask & PARALLAX_HEIGHT_BIT)
        || (textures.size() > PARALLAX_HEIGHT_SLOT && textures[PARALLAX_HEIGHT_SLOT].IsValid());
    const auto* nativeShader = standardPbr && hasHeightSlot ? resources.Get(material.shader) : nullptr;
    const bool rasterHeightMap = nativeShader && nativeShader->GetDescriptor().FindVar("parallaxDepth");
    if (rasterHeightMap) {
        mask &= ~PARALLAX_HEIGHT_BIT;
    }
    std::array<RayTextureBinding, 5> bindings{};
    for (size_t i = 0; i < textures.size(); ++i) {
        if (!textures[i]) {
            continue;
        }
        if (i == PARALLAX_HEIGHT_SLOT && rasterHeightMap) {
            continue;
        }
        if (i >= bindings.size()) {
            unresolvedTexture = true;
            continue;
        }
        mask |= 1u << i;
        const auto* texture = resources.Get(textures[i]);
        if (!texture || !texture->IsRayMaterialTexture()
            || texture->GetBindlessIndex() == INVALID_BINDLESS_INDEX) {
            continue;
        }
        bindings[i] = {textures[i], texture->GetContentVersion()};
    }
    std::memcpy(params.data() + 80, &mask, sizeof(mask));
    return ResolveTexturedSurfaceMaterial(params, standardPbr, bindings, unresolvedTexture, advancedLobes, material.dielectric);
}

} // namespace fbzz::renderer
