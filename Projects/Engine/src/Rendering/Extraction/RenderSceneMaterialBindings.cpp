/// @file    RenderSceneMaterialBindings.cpp
/// @brief   同期済み材質を GBuffer の入力に変換する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "RenderSceneMaterialBindings.hpp"
#include "RenderSceneMaterialResolver.hpp"

#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/Shaders/BuiltinShader.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <cmath>
#include <cstring>

namespace fbzz::scene::render_extraction_detail {

namespace {

struct GBufferFieldSpec {
    std::string_view name;
    uint32_t offset;
    uint32_t bytes;
};

/// @note オフセットは標準 GBuffer の MaterialCB に対応する。
constexpr std::array GBUFFER_FIELDS{
    GBufferFieldSpec{"albedo", 0, 16}, GBufferFieldSpec{"metallic", 16, 4},
    GBufferFieldSpec{"roughness", 20, 4}, GBufferFieldSpec{"normalStrength", 24, 4},
    GBufferFieldSpec{"occlusionStrength", 28, 4}, GBufferFieldSpec{"emissiveColor", 32, 12},
    GBufferFieldSpec{"emissiveScale", 44, 4}, GBufferFieldSpec{"uvTiling", 48, 8},
    GBufferFieldSpec{"uvOffset", 56, 8}, GBufferFieldSpec{"alphaCutoff", 64, 4},
    GBufferFieldSpec{"leafWindStrength", 68, 4}, GBufferFieldSpec{"leafWindFrequency", 72, 4},
    GBufferFieldSpec{"leafWindRootHeight", 76, 4}, GBufferFieldSpec{"backfaceNormal", 88, 4},
    GBufferFieldSpec{"parallaxDepth", 92, 4}};

bool IsGBufferCopyVariable(const renderer::ShaderVarDesc& variable, uint32_t bytes)
{
    return variable.IsWritable() && variable.varType == renderer::ShaderVarType::Float
        && variable.varClass == (bytes == sizeof(float) ? renderer::ShaderVarClass::Scalar : renderer::ShaderVarClass::Vector)
        && variable.rows == 1 && variable.elements == 0 && variable.size == bytes;
}

void CopyGBufferField(const std::vector<uint8_t>& source, uint32_t sourceOffset,
    std::array<uint8_t, 96>& output, uint32_t destinationOffset, uint32_t bytes)
{
    if (sourceOffset <= source.size() && bytes <= source.size() - sourceOffset) {
        std::memcpy(output.data() + destinationOffset, source.data() + sourceOffset, bytes);
    }
}

}

GBufferCopyPlan::GBufferCopyPlan(const renderer::ShaderDescriptor& descriptor)
{
    static_assert(GBUFFER_FIELDS.size() == std::tuple_size_v<decltype(fields)>);
    for (size_t index = 0; index < fields.size(); ++index) {
        const auto& spec = GBUFFER_FIELDS[index];
        auto& field = fields[index];
        field.destinationOffset = spec.offset;
        field.bytes = spec.bytes;
        if (const auto* variable = descriptor.FindVar(spec.name)) {
            field.variableIndex = static_cast<size_t>(variable - descriptor.vars.data());
            field.sourceOffset = variable->offset;
            field.writable = IsGBufferCopyVariable(*variable, field.bytes);
        }
    }
}

bool GBufferCopyPlan::Matches(const renderer::ShaderDescriptor& prepared, const renderer::ShaderDescriptor& current) const
{
    // DX12 は同じ公開版を共有する。別の記述子では名前と変数の配置を値で確認する。
    if (&prepared == &current) {
        return true;
    }
    if (prepared.cbufferSize != current.cbufferSize || prepared.vars.size() != current.vars.size()) {
        return false;
    }
    // 同じ配列を直接編集しても、欠落・同名変数を含む FindVar の先頭一致を維持する。
    for (size_t index = 0; index < prepared.vars.size(); ++index)
        if (prepared.vars[index].name != current.vars[index].name) {
            return false;
        }
    for (const auto& field : fields) {
        if (field.variableIndex == SIZE_MAX) {
            continue;
        }
        const auto& variable = current.vars[field.variableIndex];
        if (IsGBufferCopyVariable(variable, field.bytes) != field.writable
            || (field.writable && variable.offset != field.sourceOffset)) {
            return false;
        }
    }
    return true;
}

void GBufferCopyPlan::Copy(const std::vector<uint8_t>& source, std::array<uint8_t, 96>& output) const
{
    for (const auto& field : fields)
        if (field.writable) {
            CopyGBufferField(source, field.sourceOffset, output, field.destinationOffset, field.bytes);
        }
}

void CopyResolvedMaterial(renderer::RenderMaterial& output, const renderer::Material* material,
                  renderer::ResourceManager& resources, const MaterialSlot& slot, RenderMaterialResolver& materialResolver)
{
    output.valid = material != nullptr;
    if (!material) {
        output.capabilities.gbufferEquivalentShader = resources.Shaders().GetCapabilities(output.shader).SupportsGBuffer();
        return;
    }
    output.shader = material->shader;
    // 失敗したリロードの宣言を混ぜないよう、実行中のシェーダーが公開した能力を使う。
    output.shaderCapabilities = resources.Shaders().GetCapabilities(material->shader);
    output.paramsBuffer = material->paramsBuffer;
    for (size_t textureSlot = 0; textureSlot < output.textures.size() && textureSlot < material->textures.size();
         ++textureSlot) {
        output.textures[textureSlot] = material->textures[textureSlot];
    }
    // 異なるシェーダーの CB レイアウトを GBuffer の 96 バイトへ正規化する。
    output.directGBufferParams = false;
    output.gbufferParams = {};
    if (renderer::IsErrorShader(material->shaderPath)) {
        // 壊れた材質の透過・色・テクスチャ上書きで診断表示が消えないよう、実効状態を揃える。
        output.capabilities = {};
        output.capabilities.blend = renderer::BlendMode::OPAQUE_BLEND;
        output.capabilities.gbufferEquivalentShader = output.shaderCapabilities.SupportsGBuffer();
        output.renderQueue = renderer::RenderQueue::GEOMETRY;
        output.doubleSided = true;
        output.depthBias = 0;
        output.depthBiasSlope = 0;
        output.paramsBuffer = {};
        output.textures = {};
        const float magenta[] = {1, 0, 1, 1};
        std::memcpy(output.gbufferParams.data(), magenta, sizeof(magenta));
        return;
    }
    output.capabilities.gbufferEquivalentShader = output.shaderCapabilities.SupportsGBuffer();
    const GBufferCopyPlan* copyPlan = nullptr;
    const renderer::ShaderDescriptor* preparedLayout = nullptr;
    if (materialResolver.CopyPacked(slot, *material, output, resources, copyPlan, preparedLayout)) {
        return;
    }
    const float roughness = 0.5f;
    const float tiling[] = { 1.0f, 1.0f };
    std::memcpy(output.gbufferParams.data() + 20, &roughness, sizeof(roughness));
    std::memcpy(output.gbufferParams.data() + 48, tiling, sizeof(tiling));
    const auto* shader = resources.Get(material->shader);
    if (!shader) {
        return;
    }
    const auto& descriptor = shader->GetDescriptor();
    if (copyPlan && preparedLayout && copyPlan->Matches(*preparedLayout, descriptor)) {
        copyPlan->Copy(material->paramData, output.gbufferParams);
    }
    else {
        for (const auto& field : GBUFFER_FIELDS) {
            const auto* variable = descriptor.FindVar(field.name);
            if (variable && IsGBufferCopyVariable(*variable, field.bytes)) {
                CopyGBufferField(material->paramData, variable->offset, output.gbufferParams, field.offset, field.bytes);
            }
        }
    }
    if (descriptor.textureMaskOffset != UINT32_MAX) {
        CopyGBufferField(material->paramData, descriptor.textureMaskOffset, output.gbufferParams, 80, sizeof(uint32_t));
    }
    // 同じ 96 bytes でも変数の位置は異なり得る。正規化した値が一致するときだけ元 CB を共有する。
    output.directGBufferParams = material->paramData.size() == output.gbufferParams.size()
        && std::memcmp(material->paramData.data(), output.gbufferParams.data(), output.gbufferParams.size()) == 0;
    materialResolver.RememberPacked(slot, *material, output, resources.Shaders().Version());
}

}
