/// @file    RayMaterialCapabilities.cpp
/// @brief   Static canonical geometry and alpha candidate capability.
/// @author  Hasegawa Jin
/// @date    2026-10-01
#include <Graphics/Features/RayTracing/Scene/RayMaterialCapabilities.hpp>
#include <cmath>

namespace fbzz::renderer {

RayMaterialCapabilities ResolveStaticRayMaterialCapabilities(const StaticRayMaterialInput& input)
{
    const bool standardGeometry = input.standardGeometry;
    const float alpha = input.alpha;
    const float cutoff = input.cutoff;
    RayMaterialCapabilities result;
    result.staticGeometry = standardGeometry;
    if (!standardGeometry || !IsOpaqueBlend(input.blend) || !std::isfinite(alpha) || !std::isfinite(cutoff)) {
        return result;
    }
    result.opacity = input.alphaTexture ? RayOpacity::ALPHA_TEST
        : alpha >= cutoff ? RayOpacity::OPAQUE_SURFACE : RayOpacity::EMPTY;
    return result;
}

} // namespace fbzz::renderer
