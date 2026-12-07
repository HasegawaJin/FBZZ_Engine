/// @file    StaticShadowCache.cpp
/// @brief   影の静的深度キャッシュの更新 (方向光カスケードの内容署名・描き直し、Spot / Point タイルの署名と再利用)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "StaticShadowCache.hpp"
#include "../Surfaces/TerrainShadowBatch.hpp"
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::renderer::shadow_detail {

namespace {

void UpdateStaticShadowCascade(RenderPassContext& ctx, const ShadowCascade& cascade, int cascadeIndex,
    const std::vector<ShadowCaster>& casters)
{
    ctx.renderer.SetViewport(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    ctx.renderer.ClearDepthRegion(cascade.viewportX, cascade.viewportY, cascade.viewportSize, cascade.viewportSize);
    PerFrameCB frame{};
    frame.viewProjection = cascade.viewProjection;
    frame.view = cascade.view;
    frame.cameraPos = cascade.eyePos;
    frame.isOrthographic = 1.0f;
    frame.cameraPassFlag = 1.0f;
    const auto& h = ctx.handles;
    ctx.resources.Update(h.frameCB, &frame, sizeof(frame));
    EmitShadowCasters(ctx, casters, cascadeIndex, false, cascade.viewProjection,
        cascade.viewportSize, ShadowCasterFilter::STATIC_ONLY);
    SubmitTerrainShadowBatchView(ctx, cascade.frustum, cascade.viewProjection, h.shadowShader, h.defaultPSO,
        h.frameCB, h.objectCB, {}, 0, {}, false, TerrainShadowCasterFilter::STATIC_ONLY);
}

std::array<uint64_t, kMaxShadowCascades> StaticShadowContentKeys(RenderPassContext& ctx,
    const std::vector<ShadowCaster>& casters, uint32_t mask)
{
    auto keys = TerrainShadowCacheContentKeys(ctx, mask);
    for (auto& key : keys) {
        AppendContentHash(key, ctx.resources.Shaders().Version());
        AppendContentHash(key, static_cast<uint64_t>(ctx.settings.rasterGeometryMode));
        AppendContentHash(key, static_cast<uint64_t>(ctx.settings.geometryDrawMode));
    }
    for (const auto& caster : casters) {
        if (!caster.staticCache || (caster.cascadeMask & mask) == 0) {
            continue;
        }
        const auto& item = *caster.item;
        uint64_t meshKey = CONTENT_HASH_OFFSET;
        for (const auto handle : {item.Geometry().vertexBuffer, item.Geometry().indexBuffer}) {
            AppendContentHash(meshKey, handle.id);
            AppendContentHash(meshKey, handle.gen);
        }
        AppendContentHash(meshKey, item.Geometry().vertexContentVersion);
        AppendContentHash(meshKey, item.Geometry().indexContentVersion);
        AppendContentHash(meshKey, item.Geometry().indexCount);
        AppendContentHash(meshKey, item.material.doubleSided);
        AppendContentHash(meshKey, static_cast<uint32_t>(item.material.depthBias));
        AppendContentHash(meshKey, std::bit_cast<uint32_t>(item.material.depthBiasSlope));
        AppendMatrixContentHash(meshKey, caster.world);
        for (int index = 0; index < kMaxShadowCascades; ++index) {
            if ((caster.cascadeMask & mask) & (1u << index)) {
                AppendContentHash(keys[index], meshKey);
            }
        }
    }
    return keys;
}

}

ResourceHandle<TextureTag> PrepareStaticPunctualDepth(RenderPassContext& ctx,
    std::span<const PunctualShadowView> views, std::vector<ShadowCaster>& casters)
{
    auto& cache = ctx.staticPunctualShadowCache;
    if (!cache.atlas.IsValid() || views.empty()) {
        return {};
    }
    const auto atlas = ctx.Res().Target(resname::STATIC_PUNCTUAL_SHADOW_MAP);
    auto& resources = ctx.resources;
    const bool dedicatedAtlas = atlas == cache.atlas && atlas != ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP);
    const auto depth = dedicatedAtlas ? resources.RenderTargets().GetDepthTexture(atlas) : ResourceHandle<TextureTag>{};
    if (!resources.Get(depth) || !resources.Get(ctx.handles.depthCopyShader) || !resources.Get(ctx.handles.defaultPSO)
        || !resources.Get(ctx.handles.shadowShader) || !resources.Get(ctx.handles.frameCB)
        || !resources.Get(ctx.handles.objectCB) || !ctx.renderer.GetCapabilities().depthRegionClear) {
        return {};
    }

    // 範囲に入った静的キャスターの署名をタイルへ集約する。列挙順の変化では深度を作り直さない。
    uint32_t enabledMask = 0;
    for (size_t index = 0; index < views.size(); ++index) {
        if (views[index].cacheStaticDepth && views[index].viewportSize != 0) {
            enabledMask |= 1u << index;
        }
    }
    // ラスタ抽出はバッファ内容版を読まない。静的候補だけをまとめて照会し、RHI との同期を一度にする。
    std::vector<ShadowCaster*> candidates;
    std::vector<ResourceHandle<BufferTag>> buffers;
    for (auto& caster : casters) {
        if (caster.punctualCache && (caster.punctualMask & enabledMask) != 0) {
            candidates.push_back(&caster);
            buffers.push_back(caster.vertexBuffer);
            buffers.push_back(caster.indexBuffer);
        }
    }
    std::vector<BufferResourceState> states(buffers.size());
    resources.Buffers().GetStates(buffers, states);

    std::array<uint64_t, kMaxPunctualShadows> meshKeys{};
    std::array<uint32_t, kMaxPunctualShadows> meshCounts{};
    for (size_t candidateIndex = 0; candidateIndex < candidates.size(); ++candidateIndex) {
        auto& caster = *candidates[candidateIndex];
        const uint64_t vertexVersion = states[candidateIndex * 2].contentVersion;
        const uint64_t indexVersion = states[candidateIndex * 2 + 1].contentVersion;
        if (vertexVersion == 0 || indexVersion == 0) {
            caster.punctualCache = false;
            continue;
        }
        uint32_t mask = caster.punctualMask & enabledMask;
        const auto& item = *caster.item;
        uint64_t key = CONTENT_HASH_OFFSET;
        for (const auto handle : {item.Geometry().vertexBuffer, item.Geometry().indexBuffer}) {
            AppendContentHash(key, handle.id);
            AppendContentHash(key, handle.gen);
        }
        AppendContentHash(key, vertexVersion);
        AppendContentHash(key, indexVersion);
        AppendContentHash(key, item.Geometry().indexCount);
        AppendContentHash(key, item.material.doubleSided);
        AppendContentHash(key, static_cast<uint32_t>(item.material.depthBias));
        AppendContentHash(key, std::bit_cast<uint32_t>(item.material.depthBiasSlope));
        AppendMatrixContentHash(key, caster.world);
        while (mask != 0) {
            const auto index = std::countr_zero(mask);
            meshKeys[index] += key;
            ++meshCounts[index];
            mask &= mask - 1;
        }
    }

    // タイル再割当・資源の更新・キャスター変更を検知した場合は先に静的深度を描き直す。
    for (size_t index = 0; index < views.size(); ++index) {
        if (meshCounts[index] == 0) {
            continue;
        }
        const auto& view = views[index];
        const uint32_t tileX = view.viewportX / view.viewportSize;
        const uint32_t tileY = view.viewportY / view.viewportSize;
        if (tileX >= PUNCTUAL_SHADOW_TILES_PER_SIDE || tileY >= PUNCTUAL_SHADOW_TILES_PER_SIDE) {
            continue;
        }
        const uint32_t physicalTile = tileY * PUNCTUAL_SHADOW_TILES_PER_SIDE + tileX;
        const uint32_t tileBit = 1u << physicalTile;
        uint64_t key = CONTENT_HASH_OFFSET;
        AppendContentHash(key, ctx.renderInputs ? ctx.renderInputs->sceneGeneration : 0);
        AppendContentHash(key, resources.Shaders().Version());
        AppendContentHash(key, view.viewportX);
        AppendContentHash(key, view.viewportY);
        AppendContentHash(key, view.viewportSize);
        AppendContentHash(key, std::bit_cast<uint32_t>(view.texelAngularSize));
        AppendMatrixContentHash(key, view.viewProjection);
        AppendContentHash(key, meshKeys[index]);
        AppendContentHash(key, meshCounts[index]);
        if ((cache.reuseMask & tileBit) == 0 || cache.contentKeys[physicalTile] != key) {
            FBZZ_PROFILE_SCOPE("PunctualStaticShadowCache::Update");
            ctx.renderer.SetRenderTarget(atlas, resources);
            ctx.renderer.SetViewport(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
            ctx.renderer.ClearDepthRegion(view.viewportX, view.viewportY, view.viewportSize, view.viewportSize);
            PerFrameCB lightFrame{};
            lightFrame.viewProjection = view.viewProjection;
            lightFrame.view = view.view;
            lightFrame.cameraPos = view.eyePos;
            resources.Update(ctx.handles.frameCB, &lightFrame, sizeof(lightFrame));
            EmitShadowCasters(ctx, casters, static_cast<int>(index), true, view.viewProjection, view.viewportSize,
                ShadowCasterFilter::STATIC_ONLY);
            cache.updateMask |= tileBit;
            cache.contentKeys[physicalTile] = key;
        }
        cache.readyMask |= 1u << index;
        cache.publishedTileMask |= tileBit;
    }
    return depth;
}

void UpdateStaticDirectionalShadowDepth(RenderPassContext& ctx, const std::vector<ShadowCaster>& casters,
    ResourceHandle<RenderTargetTag> cacheAtlas, int cascadeCount)
{
    auto& renderer = ctx.renderer;
    auto& resources = ctx.resources;
    auto& cache = ctx.staticShadowCache;
    if (cache.cascadeMask != 0) {
        const auto keys = StaticShadowContentKeys(ctx, casters, cache.cascadeMask);
        uint32_t updates = cache.cascadeMask & ~cache.reuseMask;
        for (int index = 0; index < cascadeCount; ++index) {
            const uint32_t bit = 1u << index;
            if ((cache.cascadeMask & bit) != 0 && cache.contentKeys[index] != keys[index]) {
                updates |= bit;
            }
        }
        if (updates != 0) {
            FBZZ_PROFILE_SCOPE("ShadowStaticCache::Update");
            renderer.SetRenderTarget(cacheAtlas, resources);
            for (int index = 0; index < cascadeCount; ++index) {
                if ((updates & (1u << index)) != 0) {
                    UpdateStaticShadowCascade(ctx, ctx.Lighting().shadowCascades[index], index, casters);
                }
            }
        }
        cache.contentKeys = keys;
        cache.updateMask = updates;
        cache.readyMask = cache.cascadeMask;
    }
}

} // namespace fbzz::renderer::shadow_detail
