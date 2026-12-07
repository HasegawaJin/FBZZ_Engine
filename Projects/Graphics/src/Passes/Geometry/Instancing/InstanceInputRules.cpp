/// @file    InstanceInputRules.cpp
/// @brief   配置物の描画入力が、描画・GPU カリング・Hi-Z 遮蔽判定の前提を満たすかを調べる規則の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceInputRules.hpp"
#include "InstanceMaterialRules.hpp"
#include "InstanceResidentSet.hpp"
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer::instancing {
bool HasValidInput(const RenderPassContext& ctx,const RenderInstanceInput& input)
{
    if (!input.data) {
        return false;
    }

    // LOD 番号は固定長の GPU 配列に、レイヤー番号はビューのビットマスクに収まる必要がある。
    const bool validLodCount = input.lodCount > 0 && input.lodCount <= 4;
    if (!validLodCount) {
        return false;
    }
    if (input.layer >= 32) {
        return false;
    }
    if ((ctx.cullingMask & (1u << input.layer)) == 0) {
        return false;
    }

    const bool validPartCount = !input.parts.empty() && input.parts.size() <= 64;
    if (!validPartCount) {
        return false;
    }
    if (input.data->placements.size() > 1048576) {
        return false;
    }

    // 各 LOD に描画部品が存在することを確認してからカリングと描画を組み立てる。
    uint32_t lodMask = 0;
    for (const auto& part : input.parts) {
        if (part.lod>=input.lodCount) {
            return false;
        }
        lodMask |= 1u << part.lod;
    }
    return lodMask == (1u << input.lodCount) - 1u;
}
bool HasHiZMaterials(const RenderInstanceInput& input)
{
    bool hasOpaque=false;
    for (const auto& part : input.parts) {
        const auto& material=part.mesh.material;
        if (!material.shaderCapabilities.SupportsGBuffer()) {
            return false;
        }
        if (material.capabilities.blend!=BlendMode::OPAQUE_BLEND) {
            continue;
        }
        // A depth-biased receiver may rasterize nearer than its geometric bounds.
        if (material.depthBias!=0 || material.depthBiasSlope!=0.0f || !std::isfinite(LeafWindStrength(material))) {
            return false;
        }
        hasOpaque=true;
    }
    return hasOpaque;
}
bool IsTerrainHiZCandidate(const RenderInstanceInput& input)
{
    return !input.selectionOnly && input.data->placements.size()>=MIN_GPU_PLACEMENTS && HasHiZMaterials(input);
}
bool SupportsTerrainHiZMode(const RenderPassContext& ctx)
{
    const auto mode=ctx.settings.geometryDrawMode;
    return ctx.occlusionCullingEnabled && ctx.settings.bulkInstanceGpuCulling && ctx.settings.gpuInstancing
        && !ctx.settings.IsWireframe() && ctx.renderer.SupportsIndirectDraw()
        && (mode==GeometryDrawMode::GPU_INDIRECT || mode==GeometryDrawMode::MESH_SHADER);
}

bool HasShadowHiZBounds(const RenderInstanceInput& input)
{
    // A raster depth bias can move a caster nearer than its projected geometric bounds.
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias Depth Bias.
    return std::all_of(input.parts.begin(),input.parts.end(),[](const auto& part) {
        const auto& material=part.mesh.material;
        return material.shaderCapabilities.SupportsGBuffer() && material.depthBias==0
            && material.depthBiasSlope==0.0f && std::isfinite(LeafWindStrength(material));
    });
}

} // namespace fbzz::renderer::instancing
