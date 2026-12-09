/// @file    MaterialRaySurface.cpp
/// @brief   Material と資源から、レイ追跡用の表面入力を解決する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/RayTracing/Scene/MaterialRaySurface.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "Graphics/RHI/Materials/Material.hpp"
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include "Graphics/RHI/Shaders/IShader.hpp"
#include <cstring>

namespace fbzz::renderer {

SurfaceMaterialData ResolveRaySurface(const RaySurfaceRequest& request, ResourceManager& resources)
{
    // 材質の宣言と実際に束縛できたテクスチャから、レイ追跡用の表面入力を作る。
    const Material& material = request.material;
    const bool standardPbr = request.standardPbr;
    const bool advancedLobes = request.advancedLobes;
    bool unresolvedTexture = request.unresolvedTexture;
    const auto& textures = material.textures;
    auto params = request.canonicalParams;
    uint32_t mask = 0;
    std::memcpy(&mask, params.data() + 80, sizeof(mask));
    mask |= request.declaredTextureMask;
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
