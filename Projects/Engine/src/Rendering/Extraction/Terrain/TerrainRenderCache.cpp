/// @file    TerrainRenderCache.cpp
/// @brief   地形資源を Scene と GPU 作成元の寿命で返却する。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#include "TerrainRenderCache.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainExtractor.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "../SceneScopedGpuOwner.hpp"
#include <algorithm>
#include <memory>

namespace fbzz::scene {
namespace {
/// @brief 地形キャッシュの持ち主。Scene の解放・Entity の解放は通知、リセットは ReleaseResources で返す。
class TerrainRenderOwner final : public SceneScopedGpuOwner<TerrainRenderCache> {};
} // namespace

void ReleaseTerrainChunkBuffers(renderer::ResourceManager& resources, TerrainChunk& chunk)
{
    resources.Release(chunk.vertexBuffer);
    for (auto& buffer : chunk.indexBufferLOD) {
        resources.Release(buffer);
    }
}
void ReleaseTerrainChunks(TerrainGpuState& state, renderer::ResourceManager& resources)
{
    for (auto& [key, chunk] : state.chunks) {
        ReleaseTerrainChunkBuffers(resources, chunk);
    }
    state.chunks.clear();
}
void ReleaseTerrainGpuState(TerrainGpuState& state, renderer::ResourceManager& resources)
{
    ReleaseTerrainChunks(state, resources);
    resources.Release(state.splatIndices);
    resources.Release(state.splatWeights);
    resources.Release(state.layerBuffer);
    resources.Release(state.surfaceLayerBuffer);
    resources.Release(state.surfaceSplatIndices);
    resources.Release(state.surfaceSplatWeights);
    resources.Release(state.heights);
    resources.Release(state.patches);
    resources.Release(state.indices);
    for (auto& strip : state.rasterStrips) {
        resources.Release(strip.indices.buffer);
    }
    state = {};
}


void TerrainRenderCache::ReleaseGpu(renderer::ResourceManager& resources)
{
    for (auto& [index, state] : entities) {
        ReleaseTerrainGpuState(state, resources);
    }
    entities.clear();
    if (fallbackCreated) {
        ReleaseTerrainFallbackTextures(resources, fallback);
        fallbackCreated = false;
    }
}

void TerrainRenderCache::OnEntityReleased(uint64_t, EntityID entity, SceneGpuEntityKind kind,
    renderer::ResourceManager& resources)
{
    if (kind != SceneGpuEntityKind::TERRAIN) {
        return;
    }
    const auto found = entities.find(entity.index);
    if (found != entities.end() && found->second.entityId == entity) {
        ReleaseTerrainGpuState(found->second, resources);
        entities.erase(found);
    }
}

TerrainRenderCache& AcquireTerrainRenderCache(Scene& scene, renderer::ResourceManager& resources)
{
    auto& cache = resources.Lifetime().AcquireOwnedSystem<TerrainRenderOwner>().Acquire(scene.GetRenderSceneGeneration());
    if (!cache.fallbackCreated) {
        cache.fallback = CreateTerrainFallbackTextures(resources);
        cache.fallbackCreated = true;
    }
    return cache;
}
} // namespace fbzz::scene
