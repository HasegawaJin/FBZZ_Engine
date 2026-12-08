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
/// @brief 地形パッチ 1 枚分の描画データと、再生成が必要かの印。
struct TerrainChunk : renderer::RenderTerrainPatch {
    bool verticesDirty = true; ///< 高さの変化で頂点を作り直す必要があるか。
    bool topologyDirty = true; ///< インデックス構成の変化で作り直す必要があるか。
};
/// @brief チャンクの格子上の位置。
struct TerrainChunkKey {
    uint32_t chunkX = 0; ///< チャンクの X 方向の添字。
    uint32_t chunkZ = 0; ///< チャンクの Z 方向の添字。
    bool operator==(const TerrainChunkKey& o) const = default;
};


/// @brief TerrainChunkKey を unordered 系コンテナへ入れるためのハッシュ。
struct TerrainChunkKeyHash {
    size_t operator()(const TerrainChunkKey& key) const noexcept
    {
        const size_t hash = std::hash<uint32_t>{}(key.chunkX);
        return hash ^ (std::hash<uint32_t>{}(key.chunkZ) + 0x9e3779b9u + (hash << 6) + (hash >> 2));
    }
};
/// @brief 地形 1 個分の GPU 資源と、更新が必要かの状態。
struct TerrainGpuState {
    /// @brief 共有する格子ストリップのインデックスと寸法。
    struct RasterStrip {
        renderer::TerrainStripIndices indices; ///< ストリップのインデックス範囲。
        uint32_t columns = 0, rows = 0; ///< 格子の列数と行数。
    };

    EntityID entityId = EntityID::INVALID; ///< この状態を持つ地形の Entity。
    std::unordered_map<TerrainChunkKey, TerrainChunk, TerrainChunkKeyHash> chunks; ///< 地形のチャンクごとの描画データ。
    uint64_t surfaceRevision = UINT64_MAX, vegetationRevision = UINT64_MAX; ///< 最後に GPU へ反映した地表のリビジョン。UINT64_MAX は未反映。
    renderer::ResourceHandle<renderer::TextureTag> splatIndices; ///< 所有
    renderer::ResourceHandle<renderer::TextureTag> splatWeights; ///< 所有
    renderer::ResourceHandle<renderer::StructuredBufferTag> layerBuffer; ///< 所有
    uint32_t layerCapacity = 0; ///< layerBuffer に確保したレイヤー数。
    bool splatDynamic = false; ///< splat テクスチャを部分更新できる書き込み可能な形で持っているか。
    std::vector<renderer::TerrainLayerGpu> uploadedLayers; ///< 直前に転送したバイト列。同じなら Update を省く。
    renderer::ResourceHandle<renderer::StructuredBufferTag> heights, patches; ///< 高さの StructuredBuffer と、パッチ情報の StructuredBuffer。
    renderer::ResourceHandle<renderer::BufferTag> indices; ///< 地形メッシュのインデックスバッファ。
    std::vector<decltype(renderer::RenderTerrainPatch::gpuStartIndexLOD)> indexStarts; ///< パッチごとの LOD 別インデックス開始位置。
    uint32_t indexCount = 0, vertexCapacity = 0; ///< indices のインデックス数。
    size_t lodCount = 0; ///< 構築時に使った LOD 数。変わると作り直す。
    std::array<RasterStrip, 4> rasterStrips; ///< 通常・右端・下端・角の格子は、寸法が一致すると描画専用バッファを共有する。
    bool geometryDirty = true; ///< パッチとインデックスを作り直す必要があるか。
    bool heightsDirty = true; ///< 高さバッファ全体を転送し直す必要があるか。
    bool heightsDynamic = false; ///< 高さバッファを部分更新できる書き込み可能な形で持っているか。
    TerrainHeightRegion heightUploadRegion; ///< 次に部分転送する高さの更新範囲。
    uint64_t shadowBakeGeometryHash = 0; ///< 影ベイク用の地形形状ハッシュ。形状が変わると 0 に戻して求め直す。
    renderer::ResourceHandle<renderer::StructuredBufferTag> surfaceLayerBuffer; ///< 地表レイヤーの StructuredBuffer。
    renderer::ResourceHandle<renderer::TextureTag> surfaceSplatIndices, surfaceSplatWeights; ///< 地表レイヤーの splat インデックスと重みのテクスチャ。
    std::optional<renderer::TerrainLayerGpu> uploadedSurfaceLayer; ///< 直前に転送した地表レイヤー。同じなら転送を省く。
};


/// @brief Scene 世代 × ResourceManager ごとの地形 GPU キャッシュ。持ち主 (実装側の TerrainRenderOwner) が寿命を持つ。
/// @note 資源管理スレッド専用。Scene の解放・Entity の解放は SceneReleaseNotifier の通知、リセットは持ち主の ReleaseResources で返す。
struct TerrainRenderCache {
    /// @brief 空のキャッシュを作る。
    TerrainRenderCache() = default;
    TerrainRenderCache(const TerrainRenderCache&) = delete;
    TerrainRenderCache& operator=(const TerrainRenderCache&) = delete;
    bool splatDynamicUnavailable = false; ///< 書き込み可能な splat テクスチャを作れなかったか。true なら再試行しない。
    bool heightDynamicUnavailable = false; ///< 書き込み可能な高さバッファを作れなかったか。true なら再試行しない。
    bool fallbackCreated = false; ///< fallback を作成済みか。作成に失敗しても毎回作り直さない。
    TerrainFallbackTextures fallback; ///< 材質が無いときに使う代替テクスチャ。
    std::unordered_map<uint32_t, TerrainGpuState> entities; ///< 地形 Entity の index ごとの GPU 状態。
    uint64_t materialIndexRevision = UINT64_MAX; ///< materials を作った時点の材質索引のリビジョン。UINT64_MAX は未構築。
    int materialAssetGeneration = -1; ///< materials を作った時点の材質アセットの世代。-1 は未構築。
    std::unordered_map<std::string, asset::AssetHandle<asset::MaterialAsset>> materials; ///< 材質パスごとの読み込み済み材質アセット。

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
/// @brief Scene 世代と ResourceManager に対応するキャッシュを取得する。
/// @param[in] scene 対象の Scene。
/// @param[in] resources キャッシュの持ち主となる ResourceManager。
TerrainRenderCache& AcquireTerrainRenderCache(Scene& scene, renderer::ResourceManager& resources);
/// @brief チャンクが持つ GPU バッファを返す。
/// @param[in] resources 返却先。
/// @param[in,out] chunk 返却後は空になる。
void ReleaseTerrainChunkBuffers(renderer::ResourceManager& resources, TerrainChunk& chunk);
/// @brief 全チャンクの GPU バッファを返し、チャンクを破棄する。
/// @param[in,out] state 対象の地形の状態。
/// @param[in] resources 返却先。
void ReleaseTerrainChunks(TerrainGpuState& state, renderer::ResourceManager& resources);
/// @brief 地形 1 個分の GPU 資源を全て返す。
/// @param[in,out] state 対象の地形の状態。
/// @param[in] resources 返却先。
void ReleaseTerrainGpuState(TerrainGpuState& state, renderer::ResourceManager& resources);
} // namespace fbzz::scene
