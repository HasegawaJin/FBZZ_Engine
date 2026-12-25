/// @file    InstanceMaterialRules.hpp
/// @brief   配置物の材質から、葉の揺れ・アルファ影の要否・常駐シェーダーの種類を決める規則。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "InstanceResidentSet.hpp"
#include <Graphics/RHI/Materials/RenderMaterial.hpp>
#include <algorithm>
#include <cmath>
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
/// @brief 葉の揺れの速さ (G-buffer パラメーターの 72 バイト目) を、LeafWind.hlsli と同じ下限で返す。
inline float LeafWindFrequency(const RenderMaterial& material)
{
    float frequency = 0;
    std::memcpy(&frequency, material.gbufferParams.data() + 72, sizeof(frequency));
    return std::max(frequency, 0.01f);
}
/// @brief 揺れる葉が、ある時間に動く距離の上限を返す。
/// @param[in] material 揺れの強さと速さを持つ材質。
/// @param[in] seconds 風の時刻の差 [s]。
/// @return モデル空間の距離 [m]。揺れない材質と、時刻が同じときは 0。
/// @note LAYOUT: Assets/Shaders/Rendering/LeafWind.hlsli の式から求めた上限。揺れの式を変えたら、ここの係数も求め直すこと。
inline float LeafMotionLimit(const RenderMaterial& material, float seconds)
{
    const float strength = LeafWindStrength(material);
    if (!(strength > 0.0f)) {
        return 0.0f;
    }
    // 速さの上限は、突風 (0.65 + 0.35 * 0.47) と細かい揺れ (3.7 * 0.5) の x・z 成分を足した長さ。
    // 位置の上限は 1.6 倍なので、どれだけ時間が空いても、2 つの時刻の差は 3.2 倍を超えない。
    constexpr float MAX_SPEED = 2.858f;
    constexpr float MAX_DIFFERENCE = 3.2f;
    return strength * std::min(MAX_SPEED * LeafWindFrequency(material) * std::abs(seconds), MAX_DIFFERENCE);
}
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
