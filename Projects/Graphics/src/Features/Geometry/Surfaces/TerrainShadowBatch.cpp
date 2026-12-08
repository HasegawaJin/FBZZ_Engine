/// @file    TerrainShadowBatch.cpp
/// @brief   地形の影のキャッシュ鍵と、影ビューごとの GPU 選別 (アトラス描画より前に記録する) の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainShadowBatch.hpp"
#include <Core/Util/Fnv1a.hpp>
#include "TerrainChunkCulling.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"
#include "../Instancing/InstanceShadowBatch.hpp"
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <bit>
#include <cstdint>

namespace fbzz::renderer {

bool IsStaticShadowTerrain(const RenderPassContext& ctx, const RenderTerrainInput& input)
{
    return IsDirectionalShadowBakeTerrain(input) && input.shadowBakeGeometryHash != 0
        && (!UsesGpuIndirectTerrain(ctx) || TerrainMeshletView::IsSupported(ctx));
}

std::array<uint64_t, kMaxShadowCascades> TerrainShadowCacheContentKeys(const RenderPassContext& ctx, uint32_t mask)
{
    constexpr uint64_t HASH_OFFSET = ::fbzz::util::FNV1A_64_OFFSET_BASIS;
    std::array<uint64_t, kMaxShadowCascades> keys;
    keys.fill(HASH_OFFSET);
    mask &= (1u << kMaxShadowCascades) - 1u;
    if (!ctx.renderInputs || mask == 0) {
        return keys;
    }
    const auto append = [](uint64_t& key, uint64_t value) { key = (key ^ value) * ::fbzz::util::FNV1A_64_PRIME; };
    for (const auto& input : ctx.renderInputs->View().terrains) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0
            || !IsStaticShadowTerrain(ctx, input)) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        std::array<uint64_t, kMaxShadowCascades> patchKeys;
        patchKeys.fill(HASH_OFFSET);
        uint32_t terrainMask = 0;
        for (size_t patchIndex = 0; patchIndex < input.patches.size(); ++patchIndex) {
            const auto& patch = input.patches[patchIndex];
            const auto bounds = ComputeTerrainChunkCullBounds(world, patch.aabbMin, patch.aabbMax);
            uint32_t patchMask = 0;
            for (uint32_t candidates = mask; candidates != 0; candidates &= candidates - 1u) {
                const auto cascade = std::countr_zero(candidates);
                if (ctx.Lighting().shadowCascades[cascade].frustum.IntersectsAABB(bounds.center, bounds.halfExtents)) {
                    patchMask |= 1u << cascade;
                }
            }
            if (patchMask == 0) {
                continue;
            }
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, ctx.camera.m_position);
            if (patch.indexCountLOD[lod] == 0) {
                continue;
            }
            terrainMask |= patchMask;
            for (; patchMask != 0; patchMask &= patchMask - 1u) {
                auto& key = patchKeys[std::countr_zero(patchMask)];
                append(key, patchIndex);
                append(key, static_cast<uint64_t>(lod));
            }
        }
        if (terrainMask == 0) {
            continue;
        }
        uint64_t terrainKey = input.shadowBakeGeometryHash;
        for (const auto& row : world.m) {
            for (const float value : row) {
                append(terrainKey, std::bit_cast<uint32_t>(value));
            }
        }
        for (; terrainMask != 0; terrainMask &= terrainMask - 1u) {
            const auto cascade = std::countr_zero(terrainMask);
            append(keys[cascade], terrainKey);
            append(keys[cascade], patchKeys[cascade]);
        }
    }
    return keys;
}

PreparedTerrainShadowBatch PrepareTerrainShadowBatch(RenderPassContext& ctx,
    std::span<const InstanceShadowView> views, std::vector<ComputeCall>& commands, size_t bakedViewIndex)
{
    PreparedTerrainShadowBatch batch;
    batch.scene = ctx.renderInputs;
    batch.resourceEpoch = ctx.resources.Lifetime().CurrentEpoch();
    batch.resourceFrame = ctx.resources.Lifetime().FrameStamp();
    if (!batch.scene || batch.scene->View().terrains.empty() || !UsesGpuIndirectTerrain(ctx)
        || TerrainMeshletView::IsSupported(ctx)
        || !ctx.handles.shadowShader.IsValid() || !ctx.handles.defaultPSO.IsValid()) {
        return batch;
    }
    const auto shader = TerrainGpuResources::GpuShader(ctx.resources, TerrainShaderVariant::SHADOW);
    if (!ctx.resources.Get(shader)) {
        return batch;
    }
    const auto& terrains = batch.scene->View().terrains;
    batch.sets.resize(views.size() * terrains.size());
    for (size_t view = 0; view < views.size(); ++view) {
        for (size_t index = 0; index < terrains.size(); ++index) {
            const auto& input = terrains[index];
            if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
                continue;
            }
            if (view == bakedViewIndex && IsDirectionalShadowBakeTerrain(input)) {
                continue;
            }
            auto& prepared = batch.sets[view * terrains.size() + index];
            ComputeCall compute;
            if (!PrepareTerrainGpu(ctx, input, views[view].frustum, prepared.dispatch, false, &compute)) {
                continue;
            }
            prepared.shader = shader;
            prepared.commandIndex = commands.size();
            commands.push_back(std::move(compute));
        }
    }
    return batch;
}

} // namespace fbzz::renderer
