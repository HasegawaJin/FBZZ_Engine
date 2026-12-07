/// @file    InstanceMaterialRules.hpp
/// @brief   配置物の材質から、葉の揺れ・アルファ影の要否・常駐シェーダーの種類を決める規則。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include <Graphics/Renderer/Materials/RenderMaterial.hpp>
#include <cstring>

namespace fbzz::renderer::instancing {
/// @brief 材質の葉の揺れの強さ (G-buffer パラメーターの 68 バイト目) を返す。
inline float LeafWindStrength(const RenderMaterial& material)
{
    float strength = 0;
    std::memcpy(&strength, material.gbufferParams.data() + 68, sizeof(strength));
    return strength;
}
/// @brief 葉が揺れる材質か。揺れの強さが正なら true。
inline bool LeafAnimated(const RenderMaterial& material) { return LeafWindStrength(material)>0.0f; }
/// @brief アルファ付きの影シェーダーが必要な材質か。カットオフがあるか、葉が揺れるなら true。
inline bool UsesAlphaShadow(const RenderMaterial& material)
{
    // Instance sets carry the normalized material buffer even when surface inputs have not been extracted.
    float alphaCutoff = 0;
    std::memcpy(&alphaCutoff, material.gbufferParams.data() + 64, sizeof(alphaCutoff));
    return alphaCutoff>0.0f || material.alphaCutoff>0.0f || LeafAnimated(material);
}

/// @brief パスと材質から、常駐描画に使うシェーダーの添字を選ぶ。
inline InstanceShaderSlot ResidentShaderSlot(InstancePass pass, const RenderMaterial& material)
{
    switch (pass) {
    case InstancePass::GBUFFER:
        return RESIDENT_GBUFFER_SHADER;
    case InstancePass::FORWARD:
    case InstancePass::CAPTURE:
        return RESIDENT_FORWARD_SHADER;
    case InstancePass::SELECTION:
        return RESIDENT_SELECTION_SHADER;
    case InstancePass::VELOCITY:
        return RESIDENT_VELOCITY_SHADER;
    default:
        return UsesAlphaShadow(material) ? RESIDENT_ALPHA_SHADOW_SHADER : RESIDENT_SHADOW_SHADER;
    }
}
} // namespace fbzz::renderer::instancing
