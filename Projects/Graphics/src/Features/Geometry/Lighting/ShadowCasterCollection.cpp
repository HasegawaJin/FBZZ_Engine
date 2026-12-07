/// @file    ShadowCasterCollection.cpp
/// @brief   影 caster の収集 (静的・スキンドメッシュ) と、方向光のインスタンス描画順の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note カスケードと Spot / Point の可視判定は ShadowCasterVisibility.hpp。描画は ShadowCasterSubmission.cpp。
#include "ShadowCaster.hpp"
#include "ShadowCasterVisibility.hpp"
#include "../RenderScenePassHelpers.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Visibility/InstanceBatch.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <tuple>
#include <vector>

namespace fbzz::renderer::shadow_detail {

ShadowCasterCollector::ShadowCasterCollector(RenderPassContext& ctx, uint32_t updateMask, const math::Matrix4& sortView,
    const spatial_detail::CandidateBatch* candidates, uint32_t bakedCascadeBit)
    : m_ctx(ctx)
    , m_updateMask(updateMask)
    , m_sortView(sortView)
    , m_candidates(candidates)
    , m_bakedCascadeBit(bakedCascadeBit)
{
}

void ShadowCasterCollector::CollectStatic(std::vector<ShadowCaster>& outCasters) const
{
    Collect(outCasters, false, m_bakedCascadeBit);
}

void ShadowCasterCollector::CollectSkinned(std::vector<ShadowCaster>& outCasters) const
{
    Collect(outCasters, true, 0);
}

void ShadowCasterCollector::Collect(std::vector<ShadowCaster>& outCasters, bool skinned, uint32_t bakedCascadeBit) const
{
    RenderPassContext& ctx = m_ctx;
    const uint32_t updateMask = m_updateMask;
    const math::Matrix4& sortView = m_sortView;
    const spatial_detail::CandidateBatch* candidates = m_candidates;
    const auto& input = candidates ? *candidates->snapshot : SceneInput(ctx);
    const auto& h = ctx.handles;
    if (skinned && !h.shadowSkinnedShader.IsValid()) {
        return;
    }
    const auto collectObject = [&](const RenderObject& object) {
        if (object.skinned != skinned || !MatchesView(ctx, object) || !object.castShadows || !object.colorEligible) {
            return;
        }
        const auto bounds = RenderBounds(ctx, object);
        const bool hasBounds = bounds.radius > 0.0f;
        if (hasBounds && !renderer::IsWithinDrawDistance(CullingView(ctx),
            { bounds.center, bounds.radius, DrawDistance(ctx, object) })) {
            return;
        }
        const uint32_t cascadeMask = shadow_visibility_detail::ComputeCascadeMask(ctx, updateMask, bounds, hasBounds);
        const uint32_t punctualMask = shadow_visibility_detail::ComputePunctualMask(ctx, bounds, hasBounds);
        if (cascadeMask == 0 && punctualMask == 0) {
            return;
        }
        const math::Vector3 worldPosition{ object.world.m[0][3], object.world.m[1][3], object.world.m[2][3] };
        const float depthKey = ComputeLightDepthKey(sortView, hasBounds ? bounds.center : worldPosition);
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || item.material.capabilities.blend != renderer::BlendMode::OPAQUE_BLEND) {
                continue;
            }
            const uint32_t itemCascadeMask = (cascadeMask & bakedCascadeBit) && IsDirectionalShadowBakeMesh(object, item)
                ? cascadeMask & ~bakedCascadeBit : cascadeMask;
            if (itemCascadeMask == 0 && punctualMask == 0) {
                continue;
            }
            ShadowCaster caster;
            // Skinned item bounds describe the bind pose; only the object's current-pose bounds can reject its shadow.
            /// @see Docs/design/gpu-skinning-demand.md directional / punctual shadow の現在姿勢契約。
            caster.cascadeMask = itemCascadeMask;
            caster.punctualMask = punctualMask;
            caster.depthKey = depthKey;
            caster.objectId = item.Geometry().objectIndex + 1;
            caster.indexBuffer = item.Geometry().indexBuffer;
            caster.indexCount = item.Geometry().indexCount;
            caster.item = &item;
            caster.skinned = skinned;
            // A marked mesh that moves this frame must appear only in the live depth.
            const bool cacheDirectional = ctx.staticShadowCache.cascadeMask != 0;
            const bool cachePunctual = punctualMask != 0 && ctx.staticPunctualShadowCache.atlas.IsValid();
            const bool canCache = (cacheDirectional || cachePunctual)
                && IsDirectionalShadowBakeMesh(object, item)
                && std::memcmp(&object.world, &object.previousWorld, sizeof(object.world)) == 0;
            caster.staticCache = cacheDirectional && canCache && item.Geometry().vertexContentVersion != 0 && item.Geometry().indexContentVersion != 0;
            caster.punctualCache = cachePunctual && canCache;
            caster.world = object.world;
            if (hasBounds) {
                caster.worldSphere = {bounds.center.x, bounds.center.y, bounds.center.z, bounds.radius};
            }
            caster.lodDither = object.lodDither;
            caster.skinClusterDisplacement = object.skinClusterDisplacement;
            const bool vertexSkinning = skinned && !item.Geometry().preparedSkinning && !item.Geometry().deformedVertexBuffer.IsValid();
            caster.vertexBuffer = item.Geometry().vertexBuffer;
            if (skinned) {
                caster.vertexBuffer = vertexSkinning ? item.Geometry().skinningVertexBuffer
                    : item.Geometry().deformedVertexBuffer;
            }
            caster.shader = vertexSkinning ? h.shadowSkinnedShader : h.shadowShader;
            if (vertexSkinning) {
                caster.skinningCB = object.skinningPalette;
                caster.gpuBones = object.gpuBones;
            }
            outCasters.push_back(caster);
        }
    };
    if (candidates) {
        for (size_t position = 0; position < candidates->Size(); ++position) {
            collectObject(input.Objects()[candidates->ObjectIndex(position)]);
        }
    } else {
        for (const auto& object : input.Objects()) {
            collectObject(object);
        }
    }
}

void PrepareDirectionalShadowBatchOrder(std::vector<ShadowCaster>& casters,
    std::vector<DirectionalShadowBatchEntry>& batchOrder)
{
    FBZZ_PROFILE_SCOPE("ShadowVisibility::OrderDirectionalMeshes");
    batchOrder.reserve(casters.size());
    for (size_t casterIndex = 0; casterIndex < casters.size(); ++casterIndex) {
        auto& caster = casters[casterIndex];
        if (caster.cascadeMask == 0 || !caster.item || caster.skinned || caster.staticCache || caster.lodDither != 0.0f
            || !std::isfinite(caster.depthKey)) {
            continue;
        }
        const auto& material = caster.item->material;
        if (material.alphaCutoff > 0.0f) {
            continue;
        }
        if (ReadShadowWindStrength(material) > 0.0f) {
            continue;
        }

        caster.directionalBatchable = true;
        batchOrder.push_back({DirectionalShadowBatchKey(caster), casterIndex});
    }

    // キーが同じメッシュは、元の光源深度順を保つ。
    std::sort(batchOrder.begin(), batchOrder.end(), [](const auto& left, const auto& right) {
        return std::tie(left.key, left.casterIndex) < std::tie(right.key, right.casterIndex);
    });
}

} // namespace fbzz::renderer::shadow_detail
