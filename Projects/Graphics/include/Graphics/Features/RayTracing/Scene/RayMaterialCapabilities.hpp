/// @file    RayMaterialCapabilities.hpp
/// @brief   Raster の振り分けと独立した形状・被覆の追跡対応能力。
/// @author  Hasegawa Jin
/// @date    2026-09-30
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <cstdint>

namespace fbzz::renderer {

enum class RayOpacity : uint8_t {
    UNSUPPORTED,
    OPAQUE_SURFACE,
    ALPHA_TEST,
    EMPTY,
};

/// @note 未知の頂点変形や clip を標準 PBR として扱わない。surface / BSDF の対応は別契約。
struct RayMaterialCapabilities {
    bool staticGeometry = false; ///< 対応済みの静的頂点形式として三角形を収集できるか。
    RayOpacity opacity = RayOpacity::UNSUPPORTED; ///< レイ候補に対して使う被覆判定の分類。
};

/// @brief ResolveStaticRayMaterialCapabilities へ渡す、材質の静的な条件。
struct StaticRayMaterialInput {
    bool standardGeometry = false; ///< 標準の頂点形式で、静的に三角形を収集できる形状か。
    BlendMode blend = BlendMode::OPAQUE_BLEND; ///< 材質のブレンド方式。不透明以外は未対応になる。
    float alpha = 1.0f; ///< 材質のアルファ値。
    float cutoff = 0.0f; ///< アルファテストの閾値。
    bool alphaTexture = false; ///< アルファを持つテクスチャを使うか。
};

/// @note ALPHA_TEST requires nonopaque BLAS geometry and the same UV/LOD/cutoff at every RayQuery candidate, including shadows.
/// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#rayquery Committing nonopaque triangle candidates.
[[nodiscard]] FBZZ_GRAPHICS_API RayMaterialCapabilities ResolveStaticRayMaterialCapabilities(
    const StaticRayMaterialInput& input);

} // namespace fbzz::renderer
