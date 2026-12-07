/// @file    RayMaterialExtraction.cpp
/// @brief   RayTracing 拡張が、同期済みの材質からレイ用の表面・被覆能力を抽出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/Shaders/ShaderDescriptor.hpp>
#include <cmath>
#include <cstring>

namespace fbzz::scene::ray_tracing_extraction_detail {

void ExtractRayMaterial(const MaterialExtractionSource& input, renderer::RenderMaterial& material)
{
    const renderer::Material* source = input.source;
    const MaterialSlot& slot = input.slot;
    renderer::ResourceManager& resources = input.resources;
    const bool currentDeformationVerified = input.currentDeformationVerified;
    const auto contract = material.shaderCapabilities;
    if (!source) {
        material.capabilities.gbufferEquivalentShader = contract.SupportsGBuffer();
    }
    const bool deformationVerified = !contract.SupportsSkinning() || currentDeformationVerified;
    const bool pbr = contract.IsStandardPbr() && deformationVerified;
    const bool unclipped = contract.HasOpaqueOutput();
    const auto* shader = resources.Get(material.shader);
    const bool standardGeometry = material.valid && shader && contract.HasStandardGeometry() && deformationVerified;
    uint32_t declaredTextureMask = 0;
    bool unresolvedTexture = false;
    const auto declareTexture = [&](const std::string& name, const std::string& texturePath) {
        if (texturePath.empty()) {
            return;
        }
        for (uint32_t i = 0; i < renderer::kMaterialTextureSlotCount; ++i) {
            if (name != renderer::kMaterialTextureSlots[i].key) {
                continue;
            }
            declaredTextureMask |= 1u << i;
            return;
        }
        unresolvedTexture = true;
    };
    const auto materialAssetSnapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto slotAuthoringSnapshot = slot.ReadAuthoring();
    const auto* materialAsset = materialAssetSnapshot ? &materialAssetSnapshot->Data() : nullptr;
    const auto& textureOverrides = slotAuthoringSnapshot->Data().textureOverrides;
    // 未ロードや無効な GPU handle でも、元 .mat の texture 指定を定数材質と誤認しない。
    if (materialAsset) {
        for (const auto& [name, texturePath] : materialAsset->textures)
            if (!textureOverrides.contains(name)) {
                declareTexture(name, texturePath);
            }
    }
    for (const auto& [name, texturePath] : textureOverrides) {
        declareTexture(name, texturePath);
    }
    bool advancedLobes = false;
    if (pbr && shader && source) {
        // GBuffer の 96 bytes 外にある追加ローブを、定数 metallic / roughness と誤認しない。
        for (const auto* name : {"clearcoat", "sheen", "anisotropy"}) {
            const auto* variable = shader->GetDescriptor().FindVar(name);
            if (!variable) {
                continue;
            }
            if (variable->offset > source->paramData.size()
                || sizeof(float) > source->paramData.size() - variable->offset) {
                advancedLobes = true;
                continue;
            }
            float amount = 0;
            std::memcpy(&amount, source->paramData.data() + variable->offset, sizeof(amount));
            advancedLobes |= !std::isfinite(amount) || amount != 0;
        }
    }
    auto& payload = renderer::EditRayMaterial(material);
    payload.surface = source ? source->ResolveRaySurface(material.gbufferParams, standardGeometry && pbr,
        declaredTextureMask, unresolvedTexture, advancedLobes, resources)
        : renderer::ResolveConstantSurfaceMaterial(material.gbufferParams, false);
    // 表面解決では GPU 未転送のテクスチャ指定も残るため、被覆判定にはそのマスクを使う。
    if (unclipped) {
        // Lit / Fallback はテクスチャのアルファ値にかかわらず alpha=1 を返し、clip を実行しない。
        payload.capabilities = standardGeometry
            ? renderer::RayMaterialCapabilities{true, renderer::RayOpacity::OPAQUE_SURFACE}
            : renderer::RayMaterialCapabilities{};
    } else {
        float alpha = 0;
        float cutoff = 0;
        std::memcpy(&alpha, material.gbufferParams.data() + 12, sizeof(alpha));
        std::memcpy(&cutoff, material.gbufferParams.data() + 64, sizeof(cutoff));
        payload.capabilities = renderer::ResolveStaticRayMaterialCapabilities(standardGeometry,
            material.capabilities.blend, alpha, cutoff, (payload.surface.textureMask & 1u) != 0);
    }
    // 通常経路の描画が読む 3 つの値は、RT の型を介さず材質の欄へ写す。拡張が材質を抽出したビューでだけ設定される。
    material.alphaCutoff = payload.surface.alphaCutoff;
    material.partialCoverage = payload.capabilities.opacity == renderer::RayOpacity::ALPHA_TEST
        || payload.capabilities.opacity == renderer::RayOpacity::EMPTY;
    material.gbufferSurfaceMarker = renderer::ResolveHybridRaySurfaceMarker(payload.surface);
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
