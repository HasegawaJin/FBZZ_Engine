/// @file    TerrainRenderCache.hpp
/// @brief   Scene 世代と作成元に属する地形 GPU キャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#pragma once
#include <Engine/Reflection/References/Entity.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Rendering/SceneReleaseNotifier.hpp>
#include <Engine/Asset/AssetHandle.hpp>
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainMaterials.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fbzz::asset { struct MaterialAsset; }
namespace fbzz::scene {
class Scene;
struct TerrainChunk : renderer::RenderTerrainPatch {
    bool verticesDirty = true;
    bool topologyDirty = true;
};
struct TerrainChunkKey {
    uint32_t chunkX = 0;
    uint32_t chunkZ = 0;
    bool operator==(const TerrainChunkKey& o) const = default;
};


struct TerrainChunkKeyHash {
    size_t operator()(const TerrainChunkKey& key) const noexcept
    {
        const size_t hash = std::hash<uint32_t>{}(key.chunkX);
        return hash ^ (std::hash<uint32_t>{}(key.chunkZ) + 0x9e3779b9u + (hash << 6) + (hash >> 2));
    }
};
struct TerrainGpuState {
    struct RasterStrip {
        renderer::TerrainStripIndices indices;
        uint32_t columns = 0, rows = 0;
    };

    EntityID entityId = EntityID::INVALID;
    std::unordered_map<TerrainChunkKey, TerrainChunk, TerrainChunkKeyHash> chunks;
    uint64_t surfaceRevision = UINT64_MAX, vegetationRevision = UINT64_MAX;
    renderer::ResourceHandle<renderer::TextureTag> splatIndices; ///< 所有
    renderer::ResourceHandle<renderer::TextureTag> splatWeights; ///< 所有
    renderer::ResourceHandle<renderer::StructuredBufferTag> layerBuffer; ///< 所有
    uint32_t layerCapacity = 0;
    bool splatDynamic = false;
    std::vector<renderer::TerrainLayerGpu> uploadedLayers; ///< 直前に転送したバイト列。同じなら Update を省く。
    renderer::ResourceHandle<renderer::StructuredBufferTag> heights, patches;
    renderer::ResourceHandle<renderer::BufferTag> indices;
    std::vector<decltype(renderer::RenderTerrainPatch::gpuStartIndexLOD)> indexStarts;
    uint32_t indexCount = 0, vertexCapacity = 0;
    size_t lodCount = 0;
    std::array<RasterStrip, 4> rasterStrips; ///< 通常・右端・下端・角の格子は、寸法が一致すると描画専用バッファを共有する。
    bool geometryDirty = true;
    bool heightsDirty = true;
    bool heightsDynamic = false;
    TerrainHeightRegion heightUploadRegion;
    uint64_t shadowBakeGeometryHash = 0;
    renderer::ResourceHandle<renderer::StructuredBufferTag> surfaceLayerBuffer;
    renderer::ResourceHandle<renderer::TextureTag> surfaceSplatIndices, surfaceSplatWeights;
    std::optional<renderer::TerrainLayerGpu> uploadedSurfaceLayer;
};


/// @brief Scene 世代 × ResourceManager ごとの地形 GPU キャッシュ。持ち主 (実装側の TerrainRenderOwner) が寿命を持つ。
/// @note 資源管理スレッド専用。Scene の解放・Entity の解放は SceneReleaseNotifier の通知、リセットは持ち主の ReleaseResources で返す。
struct TerrainRenderCache {
    TerrainRenderCache() = default;
    TerrainRenderCache(const TerrainRenderCache&) = delete;
    TerrainRenderCache& operator=(const TerrainRenderCache&) = delete;
    bool splatDynamicUnavailable = false;
    bool heightDynamicUnavailable = false;
    bool fallbackCreated = false; ///< fallback を作成済みか。作成に失敗しても毎回作り直さない。
    TerrainFallbackTextures fallback;
    std::unordered_map<uint32_t, TerrainGpuState> entities;
    uint64_t materialIndexRevision = UINT64_MAX;
    int materialAssetGeneration = -1;
    std::unordered_map<std::string, asset::AssetHandle<asset::MaterialAsset>> materials;

    /// @brief 全 Entity の GPU 資源と代替テクスチャを返す。
    /// @param[in] resources 返却先。
    void ReleaseGpu(renderer::ResourceManager& resources);
    /// @brief Entity の GPU 資源を返す。
    /// @param[in] sceneGeneration Scene::GetRenderSceneGeneration の値。
    /// @param[in] entity 解放する Entity。
    /// @param[in] kind TERRAIN 以外は無視する。
    /// @param[in] resources 返却先。
    void OnEntityReleased(uint64_t sceneGeneration, EntityID entity, SceneGpuEntityKind kind,
        renderer::ResourceManager& resources);
};
TerrainRenderCache& AcquireTerrainRenderCache(Scene& scene, renderer::ResourceManager& resources);
void ReleaseTerrainChunkBuffers(renderer::ResourceManager& resources, TerrainChunk& chunk);
void ReleaseTerrainChunks(TerrainGpuState& state, renderer::ResourceManager& resources);
void ReleaseTerrainGpuState(TerrainGpuState& state, renderer::ResourceManager& resources);
} // namespace fbzz::scene
