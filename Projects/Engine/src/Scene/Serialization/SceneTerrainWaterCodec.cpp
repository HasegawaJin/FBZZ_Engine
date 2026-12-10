/// @file    SceneTerrainWaterCodec.cpp
/// @brief   シーンの保存形式から TerrainComponent / TerrainGridComponent / WaterComponent を復元するコーデック。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#include "SceneTerrainWaterCodec.hpp"
#include "SceneCodecSupport.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <algorithm>
#include <cmath>
#include <sstream>

namespace fbzz::scene::scene_codec {

namespace {

/// @brief 水の LOD 用の整数を、範囲へ丸めて読む。整数でなければ既定値を使う。
uint32_t LodInteger(const toml::table& waterTable, const char* key, int64_t fallback, int64_t minimum, int64_t maximum)
{
    const auto* node = waterTable[key].as_integer();
    return static_cast<uint32_t>((std::clamp)(node ? node->get() : fallback, minimum, maximum));
}

/// @brief 水の LOD 用の実数を、範囲へ丸めて読む。有限でなければ既定値を使う。
float LodFloat(const toml::table& waterTable, const char* key, float fallback, double minimum, double maximum)
{
    const double value = waterTable[key].value_or(static_cast<double>(fallback));
    return std::isfinite(value) ? static_cast<float>((std::clamp)(value, minimum, maximum)) : fallback;
}

/// @brief 浮力・水しぶき・波の減衰と、水面との相互作用の設定を読む。
void ReadWaterBuoyancyAndSplash(WaterComponent& water, const toml::table& waterTable)
{
    // 浮力・水しぶき・泡の設定。
    water.buoyancy = static_cast<float>(waterTable["buoyancy"].value_or(15.0));
    water.waterDrag = static_cast<float>(waterTable["waterDrag"].value_or(2.0));
    water.buoyancyDepth = static_cast<float>(waterTable["buoyancyDepth"].value_or(10.0));
    water.waveAttenuationDepth = LodFloat(waterTable, "waveAttenuationDepth", 0.0f, 0.0, 10000.0);
    water.splashEnabled = waterTable["splashEnabled"].value_or(true);
    if (const toml::table* interactionTable = waterTable["interactionSettings"].as_table()) {
        SceneReadReflector interactionReader(*interactionTable);
        water.interactionSettings.Reflect(interactionReader);
    }

}

/// @brief 遠景の海・水平線・波の設定を読む。
void ReadWaterFarOceanAndWaves(WaterComponent& water, const toml::table& waterTable, SceneReadReflector& pointReader)
{
    // 遠景の海・水平線・波の設定。
    water.farOceanEnabled = waterTable["farOceanEnabled"].value_or(false);
    water.farOceanCoverageScale = LodFloat(waterTable, "farOceanCoverageScale", 1.05f, 1.0, 2.0);
    water.farOceanRippleFadeDistance = LodFloat(waterTable, "farOceanRippleFadeDistance", 4.0f, 0.1, 1000.0);
    pointReader.Field("horizonMaterialReceiver", water.horizonMaterialReceiver);
    water.horizonMaterialAtStart = waterTable["horizonMaterialAtStart"].value_or(false);
    water.horizonMaterialBlendLength = LodFloat(waterTable, "horizonMaterialBlendLength",
        water.horizonMaterialBlendLength, 0.1, 10000.0);
    water.enableGerstnerWaves = waterTable["enableGerstnerWaves"].value_or(true);
    water.waveAmplitudeScale = static_cast<float>(waterTable["waveAmplitudeScale"].value_or(1.0));
    if (const toml::table* waveTable = waterTable["waveAuthoring"].as_table()) {
        SceneReadReflector waveReader(*waveTable);
        water.waveAuthoring.Reflect(waveReader);
    } else if (water.wavesAssetRef.path.empty()) {
        // 波の設定がない旧データでは、外洋にうねり、有限の湖と川に弱い波を設定する。
        water.waveAuthoring.preset = water.farOceanEnabled ? WaterSeaPreset::OFFSHORE : WaterSeaPreset::CALM;
    }
    water.buoyancyEnabled = waterTable["buoyancyEnabled"].value_or(true);

}

/// @brief 制御点の設定と、ベイク済みのスプライン点を読む。
void ReadWaterControlPoints(WaterComponent& water, SceneReadReflector& pointReader)
{
    ReflectControlPointSourceMode(pointReader, "pointSourceMode", water.pointSourceMode);
    ReflectControlPointRuntimeMode(pointReader, "pointRuntimeMode", water.pointRuntimeMode);
    pointReader.Field("lakePlaneHeight", water.lakePlaneHeight);
    pointReader.Field("bakedLakePlaneHeight", water.bakedLakePlaneHeight);
    ReflectWaterControlPointBindings(pointReader, water.pointBindings);
    ReflectWaterControlPointValues(pointReader, "bakedSplinePoints", water.bakedSplinePoints);
    ReflectControlPointSignature(pointReader, "bakedInputSignature", water.bakedInputSignature);
    ReflectControlPointSourceMode(pointReader, "bakedSourceMode", water.bakedSourceMode);
    ReflectControlPointVersion(pointReader, "bakedAdapterVersion", water.bakedAdapterVersion);
    pointReader.Field("bakeValid", water.bakeValid);
    if (water.pointSourceMode == ControlPointSourceMode::INLINE) {
        ReflectWaterControlPointValues(pointReader, "splinePoints", water.splinePoints);
    }
    ReflectWaterLakeIslandPoints(pointReader, water.lakeIslandPoints);

}

/// @brief 水面の形状とスプラインの設定を読む。
void ReadWaterSurfaceShape(WaterComponent& water, const toml::table& waterTable)
{
    // 水面の形状とスプラインの設定。
    water.surfaceShape = static_cast<WaterSurfaceShape>(LodInteger(waterTable, "surfaceShape", 0, 0, 2));
    water.bakedSurfaceShape = static_cast<WaterSurfaceShape>(LodInteger(waterTable, 
        "bakedSurfaceShape", static_cast<int64_t>(water.surfaceShape), 0, 2));
    water.splineSamplesPerSegment = LodInteger(waterTable, "splineSamplesPerSegment", 8, 1, 64);
    water.splineMeshCellSize = LodFloat(waterTable, "splineMeshCellSize", 2.0f, 0.05, 100.0);

}

/// @brief 適応パッチ LOD の設定を読む。パッチの解像度は 2 の累乗に切り上げる。
void ReadWaterPatchLod(WaterComponent& water, const toml::table& waterTable)
{
    // 適応パッチ LOD の設定。パッチの解像度は 2 の累乗に切り上げる。
    water.adaptivePatchLod = waterTable["adaptivePatchLod"].value_or(false);
    const uint32_t patchResolution = LodInteger(waterTable, "lodPatchResolution", 16, 2, 64);
    water.lodPatchResolution = 2;
    while (water.lodPatchResolution < patchResolution) {
        water.lodPatchResolution *= 2;
    }
    water.lodMaxDepth = LodInteger(waterTable, "lodMaxDepth", 9, 0, 10);
    water.lodMaxPatches = LodInteger(waterTable, "lodMaxPatches", 1024, 1, 4096);
    water.lodTargetPixels = LodFloat(waterTable, "lodTargetPixels", 8.0f, 1.0, 64.0);
    water.lodNearDistance = LodFloat(waterTable, "lodNearDistance", 256.0f, 0.0, 10000.0);
    water.lodNearCellSize = LodFloat(waterTable, "lodNearCellSize", 2.0f, 0.25, 100.0);
    water.lodMorphEnabled = waterTable["lodMorphEnabled"].value_or(false);
    water.lodMorphTransitionWidth = LodFloat(waterTable, "lodMorphTransitionWidth", 0.25f, 0.05, 1.0);

}

} // namespace

WaterComponent ReadWaterComponent(const toml::table& waterTable)
{
    // 基本の項目 (有効・マテリアル・範囲・解像度) を読み、範囲を超える値は丸める。
    WaterComponent water{};
    water.enabled = waterTable["enabled"].value_or(true);
    water.materialPath = waterTable["materialPath"].value_or(std::string{});
    water.wavesAssetRef.path = waterTable["wavesAssetRef"].value_or(std::string{});
    water.extentX = static_cast<float>(waterTable["extentX"].value_or(100.0));
    water.extentZ = static_cast<float>(waterTable["extentZ"].value_or(100.0));
    water.resolutionX = static_cast<uint32_t>(
        std::max<int64_t>(1, waterTable["resolutionX"].value_or(int64_t{64})));
    water.resolutionZ = static_cast<uint32_t>(
        std::max<int64_t>(1, waterTable["resolutionZ"].value_or(int64_t{64})));
    water.chunkCount = static_cast<uint32_t>(
        std::max<int64_t>(1, waterTable["chunkCount"].value_or(int64_t{4})));
    water.cameraFocusedGrid = waterTable["cameraFocusedGrid"].value_or(false);
    const float nearCellSize = static_cast<float>(waterTable["nearCellSize"].value_or(2.0));
    water.nearCellSize = std::isfinite(nearCellSize)
        ? std::clamp(nearCellSize, 0.25f, 10.0f) : 2.0f;
    ReadWaterPatchLod(water, waterTable);
    ReadWaterSurfaceShape(water, waterTable);
    // 制御点の設定と、ベイク済みのスプライン点を読む。
    SceneReadReflector pointReader(waterTable);
    ReadWaterControlPoints(water, pointReader);
    ReadWaterFarOceanAndWaves(water, waterTable, pointReader);
    ReadWaterBuoyancyAndSplash(water, waterTable);
    water.meshDirty = true;
    // 読み込み後に泡を作り直す。
    water.foamDirty = true;
    water.texDirty = true;
    return water;
}

namespace {

/// @brief 地形の復元に使う、読み込み元と複製の指定。
struct TerrainLoadOptions {
    const std::string& sourcePath; ///< シーンのパス。地形アセットの相対参照の解決に使う。
    bool passiveScripts; ///< 複製の読み込みか。true なら地形の読み込み失敗を許さない。
    PlayTerrainSnapshots* playTerrains; ///< Play 用の地形配列。無ければ null。
    size_t objectIndex; ///< 文書内の個体番号。Play 用の地形配列の引き当てに使う。
    void (*pump)(); ///< 読み込み中の UI 更新。不要なら null。
};

/// @brief Play 複製の地形を、採取済みの編集時点の配列から引き当てて整える。
/// @return 採取済みの配列が無ければ false。
bool RestorePlayTerrain(TerrainComponent& tc, const toml::table& terrainTbl, const TerrainLoadOptions& options)
{
    const auto captured = options.playTerrains->find(options.objectIndex);
    if (captured == options.playTerrains->end()) {
        return false;
    }
    tc = std::move(captured->second);
    tc.surfaceMaterial = terrainTbl["surfaceMaterial"].value_or(std::string{});
    if (tc.heightData.size() != tc.VertexCount()) {
        tc.heightData.assign(tc.VertexCount(), 0.0f);
    }
    if (tc.holeData.size() != tc.CellCount()) {
        tc.holeData.clear();
    }
    tc.EnsureSplat();
    tc.heightDirty = tc.splatDirty = tc.materialParamDirty = true;
    return true;
}

/// @brief 地形アセットのファイルを読む。通常の読み込みは失敗しても平地で続行する。
/// @return 複製の読み込みでファイルを読めなければ false。
bool LoadTerrainAssetFile(TerrainComponent& tc, const TerrainLoadOptions& options)
{
    const std::string terrainDiskPath =
        ResolveAssetDiskPathForScene(options.sourcePath, tc.terrainAssetPath);
    const bool loaded = options.passiveScripts ? TerrainAssetSerializer::LoadStrict(terrainDiskPath, tc)
        : TerrainAssetSerializer::LoadWithProgress(terrainDiskPath, tc, options.pump);
    if (loaded) {
        return true;
    }
    // 通常の読込は平地で続行できるが、複製では元と異なる地形を渡すことになるため失敗を返す。
    if (options.passiveScripts) {
        return false;
    }
    FBZZ_LOG_WARN("SceneSerializer: failed to load terrain asset '%s'",
                  terrainDiskPath.c_str());
    tc.InitFlat(0.0f);
    return true;
}

/// @brief 地形に埋め込まれた形状を読み、外部ファイルの内容を上書きする。
/// @return 複製の読み込みで形状が不正なら false。
bool ApplyInlineTerrain(TerrainComponent& tc, const toml::table& inlineData, bool passiveScripts)
{
    std::ostringstream text;
    text << inlineData;
    const auto serialized = text.str();
    const bool loaded = passiveScripts ? TerrainAssetSerializer::DeserializeStrict(serialized, tc)
        : TerrainAssetSerializer::Deserialize(serialized, tc);
    if (loaded) {
        return true;
    }
    if (passiveScripts) {
        return false;
    }
    FBZZ_LOG_WARN("SceneSerializer: invalid inline terrain geometry");
    return true;
}

/// @brief 地形の形状を、Play 用の配列・外部ファイル・平地・埋め込みの順に決めて読む。
/// @return 複製の読み込みで形状を決められなければ false。
bool LoadTerrainGeometry(TerrainComponent& tc, const toml::table& terrainTbl, const TerrainLoadOptions& options)
{
    const auto* inlineData = terrainTbl["inlineData"].as_table();
    // 複製に地形が埋め込まれていれば、その編集時点の形を使う。外部ファイルには未保存の変更が含まれない。
    const bool passiveSnapshot = options.passiveScripts && inlineData;
    if (options.playTerrains) {
        if (!RestorePlayTerrain(tc, terrainTbl, options)) {
            return false;
        }
    } else if (!tc.terrainAssetPath.empty() && !passiveSnapshot) {
        if (!LoadTerrainAssetFile(tc, options)) {
            return false;
        }
    } else if (!passiveSnapshot) {
        tc.InitFlat(0.0f);
    }
    return !inlineData || ApplyInlineTerrain(tc, *inlineData, options.passiveScripts);
}

/// @brief TerrainComponent を復元して GameObject へ追加する。
/// @return 複製の読み込みで形状を決められなければ false。
bool ReadTerrainComponent(GameObject& go, const toml::table& terrainTbl, const TerrainLoadOptions& options)
{
    TerrainComponent tc{};
    tc.terrainAssetPath = terrainTbl["terrainAssetPath"].value_or(std::string{});
    if (!LoadTerrainGeometry(tc, terrainTbl, options)) {
        return false;
    }

    tc.enabled          = terrainTbl["enabled"].value_or(true);
    tc.terrainAssetPath = terrainTbl["terrainAssetPath"].value_or(std::string{});
    const auto farLodDistance = terrainTbl["farLodDistance"].value_or(0.0f);
    tc.farLodDistance = std::isfinite(farLodDistance) && farLodDistance > 0.0f ? farLodDistance : 0.0f;

    // 層数は可変。配列の長さをそのまま層数にする (番号が層数を超える頂点は描画が既定層で補う)。
    if (const auto* layerArr = terrainTbl["layerMaterials"].as_array()) {
        const size_t layerCount = (std::min)(layerArr->size(), static_cast<size_t>(TERRAIN_MAX_LAYERS));
        tc.layerMaterials.resize(layerCount);
        for (size_t li = 0; li < layerCount; ++li) {
            tc.layerMaterials[li] = (*layerArr)[li].value_or(std::string{});
        }
    }

    // ロード後にコライダー再構築をトリガーする
    tc.colliderDirty = true;
    go.AddComponent<TerrainComponent>(std::move(tc));
    return true;
}

/// @brief TerrainGridComponent を復元する。cells は全 GO ロード後に ResolveFromScene() で解決する。
void ReadTerrainGridComponent(GameObject& go, const toml::table& tgcTbl)
{
    TerrainGridComponent tgc;
    tgc.enabled    = tgcTbl["enabled"].value_or(true);
    tgc.cellCountX = (int)tgcTbl["cellCountX"].value_or((int64_t)4);
    tgc.cellCountZ = (int)tgcTbl["cellCountZ"].value_or((int64_t)4);
    tgc.defaultColumns   = (int)tgcTbl["defaultColumns"].value_or((int64_t)65);
    tgc.defaultRows      = (int)tgcTbl["defaultRows"].value_or((int64_t)65);
    tgc.defaultCellSize  = (float)tgcTbl["defaultCellSize"].value_or(2.0);
    tgc.defaultChunkSize = (int)tgcTbl["defaultChunkSize"].value_or((int64_t)32);
    if (const auto* cellArr = tgcTbl["cells"].as_array()) {
        for (const auto& node : *cellArr) {
            tgc.cellInstanceIds.push_back(node.value_or(std::string{}));
        }
    }
    tgc.EnsureSize();
    go.AddComponent<TerrainGridComponent>(std::move(tgc));
}

} // namespace

bool ReadTerrainAndWaterComponents(GameObject& go, const toml::table& object, const std::string& sourcePath,
    bool passiveScripts, PlayTerrainSnapshots* playTerrains, size_t objectIndex, void (*pump)())
{
    const TerrainLoadOptions options{sourcePath, passiveScripts, playTerrains, objectIndex, pump};
    if (auto* terrainTbl = object["TerrainComponent"].as_table()) {
        if (!ReadTerrainComponent(go, *terrainTbl, options)) {
            return false;
        }
    }

    if (auto* tgcTbl = object["TerrainGridComponent"].as_table()) {
        ReadTerrainGridComponent(go, *tgcTbl);
    }

    // 旧シーンの波Asset・浅水減衰・モーフは無効として、材質4基波との互換を維持する。
    if (auto* waterTbl = object["WaterComponent"].as_table()) {
        go.AddComponent<WaterComponent>(ReadWaterComponent(*waterTbl));
    }
    return true;
}

void WriteTerrainGridComponent(GameObject& go, toml::table& goTbl, Scene& scene)
{
    if (auto* tgc = go.GetComponent<TerrainGridComponent>()) {
        tgc->SyncInstanceIds(scene);
        toml::table tbl;
        tbl.insert("enabled",    tgc->enabled);
        tbl.insert("cellCountX", (int64_t)tgc->cellCountX);
        tbl.insert("cellCountZ", (int64_t)tgc->cellCountZ);
        tbl.insert("defaultColumns",   (int64_t)tgc->defaultColumns);
        tbl.insert("defaultRows",      (int64_t)tgc->defaultRows);
        tbl.insert("defaultCellSize",  (double)tgc->defaultCellSize);
        tbl.insert("defaultChunkSize", (int64_t)tgc->defaultChunkSize);
        toml::array cellArr;
        for (const auto& guid : tgc->cellInstanceIds) {
            cellArr.push_back(guid);
        }
        tbl.insert("cells", std::move(cellArr));
        goTbl.insert("TerrainGridComponent", std::move(tbl));
    }
}

void WriteWaterComponent(GameObject& go, toml::table& goTbl, Scene& scene)
{
    // 解決済み波・水深snapshot・GPU資源は保存せず、材質と型指定波Assetへの参照を保存する。
    if (auto* water = go.GetComponent<WaterComponent>()) {
        toml::table waterTbl;
        waterTbl.insert("enabled",             water->enabled);
        waterTbl.insert("materialPath",        water->materialPath);
        waterTbl.insert("wavesAssetRef",       water->wavesAssetRef.path);
        waterTbl.insert("surfaceShape", static_cast<int64_t>(water->surfaceShape));
        waterTbl.insert("bakedSurfaceShape", static_cast<int64_t>(water->bakedSurfaceShape));
        waterTbl.insert("splineSamplesPerSegment", static_cast<int64_t>(water->splineSamplesPerSegment));
        waterTbl.insert("splineMeshCellSize", static_cast<double>(water->splineMeshCellSize));
        SceneWriteReflector waterPointWriter(waterTbl, &scene);
        ReflectControlPointSourceMode(waterPointWriter, "pointSourceMode", water->pointSourceMode);
        ReflectControlPointRuntimeMode(waterPointWriter, "pointRuntimeMode", water->pointRuntimeMode);
        waterPointWriter.Field("lakePlaneHeight", water->lakePlaneHeight);
        waterPointWriter.Field("bakedLakePlaneHeight", water->bakedLakePlaneHeight);
        ReflectWaterControlPointBindings(waterPointWriter, water->pointBindings);
        ReflectWaterControlPointValues(waterPointWriter, "bakedSplinePoints", water->bakedSplinePoints);
        ReflectControlPointSignature(waterPointWriter, "bakedInputSignature", water->bakedInputSignature);
        ReflectControlPointSourceMode(waterPointWriter, "bakedSourceMode", water->bakedSourceMode);
        ReflectControlPointVersion(waterPointWriter, "bakedAdapterVersion", water->bakedAdapterVersion);
        waterPointWriter.Field("bakeValid", water->bakeValid);
        if (water->pointSourceMode == ControlPointSourceMode::INLINE) {
            ReflectWaterControlPointValues(waterPointWriter, "splinePoints", water->splinePoints);
        }
        if (!water->lakeIslandPoints.empty()) {
            ReflectWaterLakeIslandPoints(waterPointWriter, water->lakeIslandPoints);
        }
        waterTbl.insert("extentX",             static_cast<double>(water->extentX));
        waterTbl.insert("extentZ",             static_cast<double>(water->extentZ));
        waterTbl.insert("resolutionX",         static_cast<int64_t>(water->resolutionX));
        waterTbl.insert("resolutionZ",         static_cast<int64_t>(water->resolutionZ));
        waterTbl.insert("chunkCount",          static_cast<int64_t>(water->chunkCount));
        waterTbl.insert("cameraFocusedGrid",   water->cameraFocusedGrid);
        waterTbl.insert("nearCellSize",        static_cast<double>(water->nearCellSize));
        waterTbl.insert("adaptivePatchLod",    water->adaptivePatchLod);
        waterTbl.insert("lodPatchResolution",  static_cast<int64_t>(water->lodPatchResolution));
        waterTbl.insert("lodMaxDepth",         static_cast<int64_t>(water->lodMaxDepth));
        waterTbl.insert("lodMaxPatches",       static_cast<int64_t>(water->lodMaxPatches));
        waterTbl.insert("lodTargetPixels",     static_cast<double>(water->lodTargetPixels));
        waterTbl.insert("lodNearDistance",     static_cast<double>(water->lodNearDistance));
        waterTbl.insert("lodNearCellSize",     static_cast<double>(water->lodNearCellSize));
        waterTbl.insert("lodMorphEnabled",     water->lodMorphEnabled);
        waterTbl.insert("lodMorphTransitionWidth", static_cast<double>(water->lodMorphTransitionWidth));
        waterTbl.insert("farOceanEnabled",      water->farOceanEnabled);
        waterTbl.insert("farOceanCoverageScale", static_cast<double>(water->farOceanCoverageScale));
        waterTbl.insert("farOceanRippleFadeDistance", static_cast<double>(water->farOceanRippleFadeDistance));
        waterPointWriter.Field("horizonMaterialReceiver", water->horizonMaterialReceiver);
        waterPointWriter.Field("horizonMaterialAtStart", water->horizonMaterialAtStart);
        waterPointWriter.Field("horizonMaterialBlendLength", water->horizonMaterialBlendLength);
        waterTbl.insert("enableGerstnerWaves", water->enableGerstnerWaves);
        waterTbl.insert("waveAmplitudeScale",  static_cast<double>(water->waveAmplitudeScale));
        waterPointWriter.BeginObject("waveAuthoring");
        water->waveAuthoring.Reflect(waterPointWriter);
        waterPointWriter.EndObject();
        waterTbl.insert("buoyancyEnabled",     water->buoyancyEnabled);
        waterTbl.insert("buoyancy",            static_cast<double>(water->buoyancy));
        waterTbl.insert("waterDrag",           static_cast<double>(water->waterDrag));
        waterTbl.insert("buoyancyDepth",       static_cast<double>(water->buoyancyDepth));
        waterTbl.insert("waveAttenuationDepth", static_cast<double>(water->waveAttenuationDepth));
        waterTbl.insert("splashEnabled",       water->splashEnabled);
        waterPointWriter.BeginObject("interactionSettings");
        water->interactionSettings.Reflect(waterPointWriter);
        waterPointWriter.EndObject();
        goTbl.insert("WaterComponent", std::move(waterTbl));
    }
}

} // namespace fbzz::scene::scene_codec
