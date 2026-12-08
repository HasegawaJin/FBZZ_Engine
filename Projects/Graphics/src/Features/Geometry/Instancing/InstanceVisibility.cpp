/// @file    InstanceVisibility.cpp
/// @brief   配置物のビュー入力の組み立てと、配置元・区画の粗い可視判定の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InstanceVisibility.hpp"
#include "InstanceLodRules.hpp"
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace fbzz::renderer::instancing {
void SetFrustumPlanes(InstanceView& view,const math::Frustum& frustum)
{
    for (size_t i=0;i<view.planes.size();++i) {
        const auto& plane=frustum.GetPlane(static_cast<int>(i));
        view.planes[i]={plane.normal.x,plane.normal.y,plane.normal.z,plane.distance};
    }
}
float ShadowLodScale(const InstanceShadowView& light,bool vegetation)
{
    constexpr float SHADOW_LOD_TEXEL_SCALE=0.5f;
    return vegetation && light.directional && !light.preserveVegetationDetail
        && std::isfinite(light.texelWorldSize) && light.texelWorldSize>0.0f
        ? SHADOW_LOD_TEXEL_SCALE/light.texelWorldSize : 0.0f;
}
void ConfigureShadowLod(InstanceView& view, const InstanceShadowView& light, bool vegetation)
{
    if (light.preserveVegetationDetail) {
        view.vegetation[2] = 0;
    }
    view.forward.w=ShadowLodScale(light,vegetation);
}
uint32_t SourceShadowMinimumLod(const InstanceSource& source,float shadowLodScale)
{
    return source.finiteBounds ? ShadowCasterMinimumLod(shadowLodScale,{0,0,0,source.maxActiveRadius}) : 0u;
}
InstanceView MakeInstanceView(const RenderPassContext& ctx,const RenderInstanceInput& input,const math::Frustum& frustum,bool shadow)
{
    InstanceView result;
    SetFrustumPlanes(result,frustum);
    const float scale=std::abs(ctx.camera.GetProjectionMatrix().m[1][1])*static_cast<float>(std::max(ctx.height,1u))*0.5f;
    result.cameraProjection={ctx.camera.m_position.x,ctx.camera.m_position.y,ctx.camera.m_position.z,scale};
    float distance=ctx.hasLayerCullDistances && ctx.cullLayerDistances[input.layer]>0 ? ctx.cullLayerDistances[input.layer] : ctx.cullMaxDistance;
    if (input.maxDistance>0) {
        distance=distance>0 ? std::min(distance,input.maxDistance) : input.maxDistance;
    }
    result.metrics={static_cast<float>(std::max(ctx.height,1u)),std::max(ctx.camera.m_near,0.001f),distance,
        GetProjectionModeTraits(ctx.camera.m_projection).shaderFlag};
    result.heights={input.lodHeights[0],input.lodHeights[1],input.lodHeights[2],input.lodHeights[3]};
    result.counts={static_cast<uint32_t>(input.data->placements.size()),input.lodCount,static_cast<uint32_t>(input.parts.size()),shadow||ctx.frustumCullingEnabled ? 1u : 0u};
    result.firstParts.fill(UINT32_MAX);
    const auto forward = ctx.camera.GetForward();
    result.forward = {forward.x, forward.y, forward.z, 0};
    result.culling={std::max(ctx.cullingBoundsPadding,0.0f),shadow ? 0.0f : ctx.smallObjectScreenHeight,ctx.cullDistanceSpherical ? 0.0f : 1.0f,
        !shadow && IsViewOcclusionCurrent(ctx) ? 1.0f : 0.0f};
    if (input.vegetationBudget.enabled) {
        const auto& budget=input.vegetationBudget;
        result.vegetation=shadow ? std::array{0u,0u,budget.shadowDetailPerCell,0u}
            : std::array{budget.drawDetailPerCell,budget.nearDetailPerCell,0u,0u};
    }
    for (uint32_t i=0;i<input.parts.size();++i) {
        if (result.firstParts[input.parts[i].lod]==UINT32_MAX) {
            result.firstParts[input.parts[i].lod]=i;
        }
    }
    return result;
}
/// @note Partial edits only expand the cached union; retaining old extents cannot hide a live placement.
/// @see Docs/design/instanced-mesh.md
VisibilityResult BoundsVisibility(math::Vector3 lowBound,math::Vector3 highBound,const InstanceView& view,const math::Frustum& frustum)
{
    const auto center=lowBound*0.5f+highBound*0.5f;
    const float padding=view.culling.x;
    const auto extents=(highBound-lowBound)*0.5f+math::Vector3{padding,padding,padding};
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)
        || !std::isfinite(extents.x) || !std::isfinite(extents.y) || !std::isfinite(extents.z)) {
        return VisibilityResult::VISIBLE;
    }
    if (view.counts[3] && !frustum.IntersectsAABB(center,extents)) {
        return VisibilityResult::FRUSTUM_CULLED;
    }
    if (view.metrics.z<=0) {
        return VisibilityResult::VISIBLE;
    }
    const math::Vector3 camera{view.cameraProjection.x,view.cameraProjection.y,view.cameraProjection.z};
    if (view.culling.z>0.5f) {
        const math::Vector3 forward{view.forward.x,view.forward.y,view.forward.z};
        const float reach=std::abs(forward.x)*extents.x+std::abs(forward.y)*extents.y+std::abs(forward.z)*extents.z;
        return math::Vector3::Dot(center-camera,forward)-reach>view.metrics.z
            ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
    }
    const auto low=center-extents,high=center+extents;
    const math::Vector3 nearest{std::clamp(camera.x,low.x,high.x),std::clamp(camera.y,low.y,high.y),std::clamp(camera.z,low.z,high.z)};
    return (nearest-camera).Length()>view.metrics.z ? VisibilityResult::DISTANCE_CULLED : VisibilityResult::VISIBLE;
}
VisibilityResult SourceVisibility(const InstanceSource& source,const InstanceView& view,const math::Frustum& frustum)
{
    return source.hasBounds && source.finiteBounds
        ? BoundsVisibility(source.boundsMin,source.boundsMax,view,frustum) : VisibilityResult::VISIBLE;
}

VisibilityResult CellVisibility(const VegetationCell& cell,const InstanceView& view,std::span<const math::Frustum> frusta)
{
    for (const auto& frustum : frusta) {
        const auto visibility=BoundsVisibility(cell.low,cell.high,view,frustum);
        if (visibility!=VisibilityResult::FRUSTUM_CULLED) {
            return visibility;
        }
    }
    return VisibilityResult::FRUSTUM_CULLED;
}

bool IsVegetationCellOccluded(const VegetationCell& cell, float boundsPadding, const OcclusionCuller* occlusion)
{
    if (!occlusion) {
        return false;
    }

    // 個体の変形を含む区画全体が隠れた場合だけ、区画内の配置をまとめて除外する。
    const math::Vector3 padding{boundsPadding, boundsPadding, boundsPadding};
    return !occlusion->TestAabb(cell.low - padding, cell.high + padding);
}

void CountRejected(RenderPassContext& ctx,VisibilityResult result,int count)
{
    switch (result) {
    case VisibilityResult::FRUSTUM_CULLED:
        ctx.statsFrustumCulled+=count;
        break;
    case VisibilityResult::DISTANCE_CULLED:
        ctx.statsDistanceCulled+=count;
        break;
    case VisibilityResult::SMALL_OBJECT_CULLED:
        ctx.statsSmallObjectCulled+=count;
        break;
    case VisibilityResult::VISIBLE:
        break;
    }
}
} // namespace fbzz::renderer::instancing
