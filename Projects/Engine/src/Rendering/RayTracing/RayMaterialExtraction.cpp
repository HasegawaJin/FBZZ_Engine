/// @file    RayMaterialExtraction.cpp
/// @brief   RayTracing 拡張が、同期済みの材質からレイ用の表面・被覆能力を抽出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RayTracingExtraction.hpp"
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Graphics/Features/RayTracing/RayRenderPayloads.hpp>
#include <Graphics/Features/RayTracing/Scene/MaterialRaySurface.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Geometry/RenderGeometryInput.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/Buffers/IBuffer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Shaders/ShaderDescriptor.hpp>
#include <cmath>
#include <cstring>

namespace fbzz::scene::ray_tracing_extraction_detail {
namespace {

/// @brief 省略したバインディングの復元時に、形状抽出の後で更新された頂点・インデックス・変形後頂点の版と頂点の幅を取り込む。
/// @param[in,out] item 版を書き直す描画項目。
/// @param[in,out] resources 頂点・インデックス・変形後頂点のバッファを引く資源の管理器。
/// @param[in] skinned 項目の物体がスキニングされているか。
/// @return スキニングされた項目の変形後頂点が、標準の頂点の幅で版を持っているか。
bool RefreshRayGeometryVersions(renderer::RenderMeshItem& item, renderer::ResourceManager& resources, bool skinned)
{
    auto& geometry = item.EditGeometry();
    const auto* vertices = resources.Get(geometry.vertexBuffer);
    const auto* indices = resources.Get(geometry.indexBuffer);
    const auto* deformed = resources.Get(geometry.deformedVertexBuffer);
    geometry.vertexContentVersion = vertices ? vertices->GetContentVersion() : 0;
    geometry.indexContentVersion = indices ? indices->GetContentVersion() : 0;
    geometry.deformedContentVersion = deformed ? deformed->GetContentVersion() : 0;
    if (vertices) {
        geometry.vertexStride = vertices->GetStride();
    }
    return skinned && deformed && geometry.deformedContentVersion != 0
        && deformed->GetStride() == sizeof(renderer::Vertex);
}

/// @brief 抽出済みの変形後頂点が、現在のバッファの版と一致するかを確かめる。
/// @param[in] item 抽出済みの変形後頂点の版を持つ描画項目。
/// @param[in,out] resources 変形後頂点のバッファを引く資源の管理器。
/// @param[in] skinned 項目の物体がスキニングされているか。
/// @return 変形後頂点が標準の頂点の幅で、版が抽出時と同じなら true。
bool VerifyRayDeformation(const renderer::RenderMeshItem& item, renderer::ResourceManager& resources, bool skinned)
{
    const auto* deformed = skinned && item.Geometry().deformedContentVersion != 0
        ? resources.Get(item.Geometry().deformedVertexBuffer) : nullptr;
    return deformed && deformed->GetStride() == sizeof(renderer::Vertex)
        && deformed->GetContentVersion() == item.Geometry().deformedContentVersion;
}

/// @brief 材質が宣言したテクスチャの slot マスクと、既知の slot に解決できなかった宣言の有無。
struct DeclaredTextures {
    uint32_t mask = 0;
    bool unresolved = false;
};

/// @brief 材質アセットとスロットの上書きから、宣言済みのテクスチャを集める。
DeclaredTextures CollectDeclaredTextures(const MaterialSlot& slot)
{
    DeclaredTextures declared;
    const auto declareTexture = [&](const std::string& name, const std::string& texturePath) {
        if (texturePath.empty()) {
            return;
        }
        for (uint32_t i = 0; i < renderer::kMaterialTextureSlotCount; ++i) {
            if (name != renderer::kMaterialTextureSlots[i].key) {
                continue;
            }
            declared.mask |= 1u << i;
            return;
        }
        declared.unresolved = true;
    };
    const auto materialAssetSnapshot = asset::ReadMaterialAuthoring(slot.GetMaterialAsset());
    const auto slotAuthoringSnapshot = slot.ReadAuthoring();
    const auto* materialAsset = materialAssetSnapshot ? &materialAssetSnapshot->Data() : nullptr;
    const auto& textureOverrides = slotAuthoringSnapshot->Data().textureOverrides;
    // 未ロードや無効な GPU handle でも、元 .mat の texture 指定を定数材質と誤認しない。
    if (materialAsset) {
        for (const auto& [name, texturePath] : materialAsset->textures) {
            if (!textureOverrides.contains(name)) {
                declareTexture(name, texturePath);
            }
        }
    }
    for (const auto& [name, texturePath] : textureOverrides) {
        declareTexture(name, texturePath);
    }
    return declared;
}

/// @brief GBuffer の 96 bytes 外にある追加ローブ (clearcoat / sheen / anisotropy) が有効か。
/// @note 範囲外の変数は有効とみなし、定数 metallic / roughness と誤認しない。
bool HasAdvancedLobes(const renderer::IShader& shader, const renderer::Material& source)
{
    bool advancedLobes = false;
    for (const auto* name : {"clearcoat", "sheen", "anisotropy"}) {
        const auto* variable = shader.GetDescriptor().FindVar(name);
        if (!variable) {
            continue;
        }
        if (variable->offset > source.paramData.size()
            || sizeof(float) > source.paramData.size() - variable->offset) {
            advancedLobes = true;
            continue;
        }
        float amount = 0;
        std::memcpy(&amount, source.paramData.data() + variable->offset, sizeof(amount));
        advancedLobes |= !std::isfinite(amount) || amount != 0;
    }
    return advancedLobes;
}

} // namespace

void ExtractRayMaterial(const MaterialExtractionSource& input, renderer::RenderMaterial& material)
{
    const renderer::Material* source = input.source;
    const MaterialSlot& slot = input.slot;
    renderer::ResourceManager& resources = input.resources;
    // 復元時は形状の版を取り込み直し、通常時は抽出済みの版が現在のバッファと一致するかを確かめる。
    const bool currentDeformationVerified = input.restoringBindings
        ? RefreshRayGeometryVersions(input.item, resources, input.skinned)
        : VerifyRayDeformation(input.item, resources, input.skinned);
    const auto contract = material.shaderCapabilities;
    if (!source) {
        material.capabilities.gbufferEquivalentShader = contract.SupportsGBuffer();
    }
    const bool deformationVerified = !contract.SupportsSkinning() || currentDeformationVerified;
    const bool pbr = contract.IsStandardPbr() && deformationVerified;
    const bool unclipped = contract.HasOpaqueOutput();
    const auto* shader = resources.Get(material.shader);
    const bool standardGeometry = material.valid && shader && contract.HasStandardGeometry() && deformationVerified;
    const auto declared = CollectDeclaredTextures(slot);
    const bool advancedLobes = pbr && shader && source && HasAdvancedLobes(*shader, *source);
    auto& payload = renderer::EditRayMaterial(material);
    payload.surface = source ? renderer::ResolveRaySurface({.material = *source, .canonicalParams = material.gbufferParams, .standardPbr = standardGeometry && pbr, .declaredTextureMask = declared.mask, .unresolvedTexture = declared.unresolved, .advancedLobes = advancedLobes}, resources)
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
        payload.capabilities = renderer::ResolveStaticRayMaterialCapabilities({.standardGeometry = standardGeometry, .blend = material.capabilities.blend, .alpha = alpha, .cutoff = cutoff, .alphaTexture = (payload.surface.textureMask & 1u) != 0});
    }
    // 通常経路の描画が読む 3 つの値は、RT の型を介さず材質の欄へ写す。拡張が材質を抽出したビューでだけ設定される。
    material.alphaCutoff = payload.surface.alphaCutoff;
    material.partialCoverage = payload.capabilities.opacity == renderer::RayOpacity::ALPHA_TEST
        || payload.capabilities.opacity == renderer::RayOpacity::EMPTY;
    material.gbufferSurfaceMarker = renderer::ResolveHybridRaySurfaceMarker(payload.surface);
}

} // namespace fbzz::scene::ray_tracing_extraction_detail
