/// @file    RenderTerrainExtractor.cpp
/// @brief   地形の描画入力を組み立てる。
/// @author  Hasegawa Jin
/// @date    2026-06-18

#include <Graphics/Frame/RenderData/EffectRenderInputs.hpp>
#include "../RenderCandidateLease.hpp"
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include "../RenderExtractionPhases.hpp"
#include "RenderTerrainExtraction.hpp"
#include "../../Passes/Debug/SelectionPasses.hpp"
#include "../../Passes/Geometry/SceneGeometryPasses.hpp"
#include <Engine/Rendering/Extraction/Terrain/RenderTerrainExtractor.hpp>
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Water/Surface/WaterExclusion.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <optional>
#include <utility>

namespace fbzz::scene {

namespace {

float ResolveTerrainFarLodDistance(const TerrainComponent& terrain)
{
    return std::isfinite(terrain.farLodDistance) ? (std::max)(terrain.farLodDistance, 0.0f) : 0.0f;
}

void ApplyTerrainFiberSettings(Scene& scene, EntityID entity, uint32_t layerCount,
    std::optional<math::Vector4>& grassWaterClip, renderer::RenderTerrainInput& input)
{
    const auto* fiber = scene.GetComponent<FiberComponent>(entity);
    input.fiberSurface = fiber && fiber->m_enabled && !fiber->m_materialPath.empty();
    if (!input.fiberSurface) {
        return;
    }

    // 草の描画距離は常に渡し、遠景を地表色へ置き換える設定だけを追加で検査する。
    input.fiberDistanceLod = fiber->m_distanceLod;
    input.fiberLodFar = std::isfinite(fiber->m_lodFar) ? std::max(fiber->m_lodFar, 0.1f) : 40.0f;
    if (fiber->m_mode != FiberRenderMode::BLADE || !fiber->m_distanceLod) {
        return;
    }
    const bool hasBlades = fiber->m_bladeDensity > 0.0f && fiber->m_densityScale > 0.0f && fiber->m_lengthScale > 0.0f;
    if (!hasBlades || fiber->m_terrainLayer >= static_cast<int>(layerCount)) {
        return;
    }
    if (!std::isfinite(fiber->m_lodNear) || !std::isfinite(fiber->m_lodFar)) {
        return;
    }
    const auto& groundColor = fiber->m_terrainGroundColor;
    const bool validGroundCover = std::isfinite(fiber->m_terrainGroundCover) && fiber->m_terrainGroundCover > 0.0f
        && std::isfinite(groundColor.x) && std::isfinite(groundColor.y) && std::isfinite(groundColor.z);
    if (!validGroundCover) {
        return;
    }

    // 地表色を適用する LOD の区間とレイヤーしきい値を揃え、水中には適用しないようにする。
    const float nearDistance = std::max(fiber->m_lodNear, 0.0f);
    const float farDistance = std::max(fiber->m_lodFar, nearDistance + 0.1f);
    const float sparseStart = fiber->m_terrainSparseLodStart;
    const float fullDistance = sparseStart > nearDistance && sparseStart < farDistance ? sparseStart : farDistance;
    const float threshold = std::isfinite(fiber->m_terrainLayerThreshold)
        ? std::clamp(fiber->m_terrainLayerThreshold, 0.0f, 1.0f) : 0.0f;
    if (!grassWaterClip) {
        grassWaterClip = GetTerrainGrassWaterClip(scene);
    }
    input.constants.grassGroundWaterClip = *grassWaterClip;
    input.constants.grassGroundLod = {nearDistance, fullDistance, static_cast<float>(fiber->m_terrainLayer), threshold};
    input.constants.grassGroundColor = {std::clamp(groundColor.x, 0.0f, 1.0f), std::clamp(groundColor.y, 0.0f, 1.0f),
        std::clamp(groundColor.z, 0.0f, 1.0f), std::clamp(fiber->m_terrainGroundCover, 0.0f, 1.0f)};
}

}

math::Vector4 GetTerrainGrassWaterClip(Scene& scene)
{
    math::Vector4 terrainWaterClip{};
    for (EntityID id : scene.GetEntities<WaterComponent>()) {
        const auto* owner = scene.GetGameObject(id);
        const auto* water = scene.GetComponent<WaterComponent>(id);
        if (!owner || !owner->activeInHierarchy() || !water || !water->enabled
            || !WaterSurfaceUsesHorizon(*water) || !IsWaterSurfaceSupported(*water, owner->transform)) {
            continue;
        }
        const auto* exclusions = WaterSurfaceExclusions(*water, WaterSurfaceReadView::LIVE_QUERY);
        if (exclusions && (!exclusions->valid || !exclusions->boxes.empty())) {
            continue;
        }
        // PCG の岸辺の余白と揃える。静水面を基準にすることで、波が動いても植生の配置は変わらない。
        const float dryHeight = owner->transform.worldPosition.y + 0.15f;
        if (terrainWaterClip.y == 0.0f || dryHeight > terrainWaterClip.x) {
            terrainWaterClip = {dryHeight, 1.0f, 0.0f, 0.0f};
        }
    }
    return terrainWaterClip;
}

namespace {

/// @brief 地形の収集中にエンティティをまたいで共有する状態と、診断用の区間時間。
struct TerrainCollectState {
    TerrainRenderCache* cache = nullptr;                  ///< 地形ごとの GPU キャッシュ
    const terrain_extraction_detail::TerrainGridLookup* gridLookup = nullptr; ///< 地形グリッド上の位置の索引
    ActiveWeather weather;                                ///< シーンの天候 (ループの外で一度だけ引く)
    bool useGpuGeometry = false;                          ///< GPU 駆動のジオメトリ入力を作るか
    const RenderSelectionLookup* selection = nullptr;     ///< 選択中のオブジェクト
    std::optional<math::Vector4> grassWaterClip;          ///< 草の水面クリップ (最初に必要になったとき求める)
    terrain_extraction_detail::TerrainChunkScratch scratch; ///< チャンク準備の作業領域
    bool collectPhases = false;                           ///< 区間時間を集計するか
    int64_t layersNs = 0;                                 ///< レイヤー準備の累計時間
    int64_t patchesNs = 0;                                ///< パッチ準備の累計時間
    int64_t setupNs = 0;                                  ///< 前準備の累計時間
};

/// @brief GPU 駆動のジオメトリ (間接描画・メッシュシェーダー) を使う設定か。
bool UsesGpuTerrainGeometry(const RenderViewInputs& context)
{
    const auto drawMode = context.settings.geometry.drawMode;
    return context.info.SupportsIndirectDraw()
        && (drawMode == renderer::GeometryDrawMode::GPU_INDIRECT || drawMode == renderer::GeometryDrawMode::MESH_SHADER);
}

/// @brief プロファイラーが地形の区間時間を要求しているか。
bool IsTerrainPhaseCaptureRequested()
{
    if (!profiler::Profiler::IsEnabled()) {
        return false;
    }
    const auto filter = profiler::Profiler::GetRequestedCaptureFilter();
    return filter.scope == "RenderSceneExtractor::Terrains"
        && (filter.category.empty() || filter.category == "General");
}

/// @brief 地形 1 つ分の定数バッファを、ワールド行列・天候・レイヤー・スプラットの情報から作る。
renderer::TerrainObjectCB BuildTerrainObjectConstants(const TerrainComponent& terrain, const math::Matrix4& terrainToWorld,
    const ActiveWeather& weather, const terrain_extraction_detail::TerrainLayerBinding& layerBinding)
{
    renderer::TerrainObjectCB constants{};
    constants.worldMatrix = terrainToWorld;
    constants.worldInvTranspose = math::Matrix4::InverseTransposeAffine(terrainToWorld);
    constants.wvpMatrix   = terrainToWorld;
    constants.weather = { weather.wetness, weather.darkening, weather.puddleAmount,
        ResolveTerrainFarLodDistance(terrain) };
    constants.terrainParams = {
        static_cast<float>(terrain.columns - 1) * terrain.cellSize,
        static_cast<float>(terrain.rows - 1) * terrain.cellSize,
        terrain.heightBlendDepth,
        layerBinding.usesAutoBlend ? 1.0f : 0.0f };
    constants.layerBufferIndex = layerBinding.bufferIndex;
    constants.layerCount       = layerBinding.layerCount;
    constants.splatColumns     = terrain.HasValidSplat() ? static_cast<uint32_t>(terrain.columns) : 1u;
    constants.splatRows        = terrain.HasValidSplat() ? static_cast<uint32_t>(terrain.rows) : 1u;
    return constants;
}

/// @brief 描画できる地形か (有効で高さデータがあり、階層上でアクティブ) を調べ、満たせば地形を返す。
TerrainComponent* FindDrawableTerrain(Scene& scene, EntityID entity)
{
    auto* ownerObject = scene.GetGameObject(entity);
    auto* terrainComponent = scene.GetComponent<TerrainComponent>(entity);
    if (!ownerObject || !terrainComponent) {
        return nullptr;
    }
    auto& terrain = *terrainComponent;
    if (!terrain.enabled || terrain.heightData.empty()) {
        return nullptr;
    }

    assert(terrain.heightData.size() == static_cast<size_t>(terrain.columns)
                                      * static_cast<size_t>(terrain.rows));
    assert(terrain.chunkSize > 0);

    return ownerObject->activeInHierarchy() ? terrainComponent : nullptr;
}

/// @brief 描画する地形 1 つの識別と、準備済みのレイヤー束縛。
struct TerrainDrawTarget {
    EntityID entity;                                              ///< 地形のエンティティ
    TerrainComponent* terrain = nullptr;                          ///< 地形コンポーネント
    terrain_extraction_detail::TerrainLayerBinding layerBinding{}; ///< レイヤーバッファの束縛
};

/// @brief 地形 1 つのパッチ・GPU ジオメトリ・影ベイク・表面を準備して、出力へ追加する。
void ExtractTerrainInput(const RenderViewInputs& context, TerrainCollectState& state, const TerrainDrawTarget& target,
    renderer::RenderTerrainInput& input, renderer::EffectRenderInputs& output)
{
    using namespace terrain_extraction_detail;
    const EntityID entity = target.entity;
    auto& terrain = *target.terrain;
    const auto& layerBinding = target.layerBinding;
    auto& scene = context.scene;
    auto& resources = context.resources;
    const TerrainNeighbors neighbors = ResolveTerrainNeighbors(scene, *state.gridLookup, entity);
    TerrainGpuState& gpu = state.cache->entities[entity.index];

    const math::Matrix4 terrainToWorld = scene.GetGameObject(entity)->transform.GetWorldMatrix();
    input.layer = static_cast<uint32_t>(scene.GetGameObject(entity)->layer);
    input.constants = BuildTerrainObjectConstants(terrain, terrainToWorld, state.weather, layerBinding);
    input.splatIndices = gpu.splatIndices;
    input.splatWeights = gpu.splatWeights;
    input.chunkWorldSize = static_cast<float>(terrain.chunkSize) * terrain.cellSize;
    ApplyTerrainFiberSettings(scene, entity, layerBinding.layerCount, state.grassWaterClip, input);
    input.selected = state.selection->Contains(entity);
    PrepareTerrainPatches(gpu, terrain, neighbors, input, state.scratch, context);
    if (state.useGpuGeometry) {
        PrepareTerrainGpuGeometry(gpu, terrain, neighbors, input, *state.cache, context);
    }
    if ((context.directionalShadowBakeEnabled || context.staticShadowCache.cascadeMask != 0) && !input.patches.empty()) {
        if (!gpu.shadowBakeGeometryHash) {
            gpu.shadowBakeGeometryHash = TerrainShadowBakeGeometryHash(terrain, input.patches);
        }
        input.shadowBakeGeometryHash = gpu.shadowBakeGeometryHash;
        input.shadowBakeStatic = input.shadowBakeGeometryHash != 0;
    }
    ExtractTerrainSurface(*state.cache, terrain, gpu, input, resources, output);
    output.terrains.push_back(std::move(input));
}

/// @brief 描画する地形 1 つを処理する。LOD 数の変化・スプラット更新・レイヤー準備のあと、入力を組み立てて出力へ追加する。
void CollectOneTerrain(const RenderViewInputs& context, TerrainCollectState& state, EntityID entity,
    renderer::EffectRenderInputs& output)
{
    using namespace terrain_extraction_detail;
    auto& scene = context.scene;
    auto& resources = context.resources;
    detail::RenderPhaseTimer<> setupTimer(state.setupNs, state.collectPhases);
    auto* terrainComponent = FindDrawableTerrain(scene, entity);
    if (!terrainComponent) {
        return;
    }
    auto& terrain = *terrainComponent;

    renderer::RenderTerrainInput input;
    input.farLodDistance = ResolveTerrainFarLodDistance(terrain);
    const size_t lodCount = input.LODCount();

    TerrainGpuState& gpu = state.cache->entities[entity.index];
    if (gpu.lodCount != lodCount) {
        EraseTerrainChunkCache(gpu, resources);
        gpu.lodCount = lodCount;
    }
    UpdateSplatTextures(*state.cache, gpu, terrain, context.resourceOps, resources);
    setupTimer.Finish();
    detail::RenderPhaseTimer<> layersTimer(state.layersNs, state.collectPhases);

    const auto layerBinding = PrepareTerrainLayers(*state.cache, gpu, terrain, resources);
    layersTimer.Finish();
    detail::RenderPhaseTimer<> patchesTimer(state.patchesNs, state.collectPhases);
    // 添字が無いと ResourceDescriptorHeap の範囲外を読む。描かない方が原因を切り分けやすい。
    if (layerBinding.bufferIndex == renderer::INVALID_BINDLESS_INDEX) {
        return;
    }
    ExtractTerrainInput(context, state, {entity, &terrain, layerBinding}, input, output);
}

}

void CollectTerrainInputs(const RenderViewInputs& context, renderer::EffectRenderInputs& output)
{
    using namespace terrain_extraction_detail;

    auto& scene = context.scene;
    auto& resources = context.resources;
    TerrainCollectState state;
    state.cache = &AcquireTerrainRenderCache(scene, resources);
    ReleaseRemovedTerrainResources(*state.cache, scene, resources);
    const TerrainGridLookup gridLookup(FindActiveTerrainGrid(scene));
    state.gridLookup = &gridLookup;

    // 天候はシーンに 1 つ。TerrainGrid では地形が何十個も回るのでループの外で引く。
    state.weather = FindActiveWeather(scene);
    state.useGpuGeometry = UsesGpuTerrainGeometry(context);

    detail::RenderCandidateLease candidateLease;
    auto& candidates = candidateLease.Entities();
    const auto entities = scene.GetEntities<TerrainComponent>();
    candidates.assign(entities.begin(), entities.end());
    const RenderSelectionLookup selection(context.settings.selection.selectedObjects);
    state.selection = &selection;
    state.collectPhases = IsTerrainPhaseCaptureRequested();
    // 隣接タイルを先に失効させ、同じフレームの出力が破棄済みバッファを参照しないようにする。
    for (const EntityID entity : candidates) {
        detail::RenderPhaseTimer<> setupTimer(state.setupNs, state.collectPhases);
        RefreshTerrainGeometry(*state.cache, scene, gridLookup, entity, resources);
    }
    for (const EntityID entity : candidates) {
        CollectOneTerrain(context, state, entity, output);
    }
    if (state.collectPhases) {
        profiler::Profiler::PushSample({"RenderSceneExtractor::Terrains::Setup", "General"}, static_cast<double>(state.setupNs) / 1000000.0);
        profiler::Profiler::PushSample({"RenderSceneExtractor::Terrains::Layers", "General"}, static_cast<double>(state.layersNs) / 1000000.0);
        profiler::Profiler::PushSample({"RenderSceneExtractor::Terrains::Patches", "General"}, static_cast<double>(state.patchesNs) / 1000000.0);
    }
}

}
