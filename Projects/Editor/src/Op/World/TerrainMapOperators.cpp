/// @file    TerrainMapOperators.cpp
/// @brief   Terrain の地形マップ生成 (流れ・生息域) と素材ベイクの Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "TerrainOperatorsInternal.hpp"

#include <Editor/Op/OperatorGroups.hpp>
#include "TerrainBrushOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Inspector/Authoring/TerrainWaterDefaults.hpp>
#include <Tools/TerrainAssetFiles.hpp>
#include <Tools/TerrainAuthoring.hpp>
#include <Tools/TerrainBrush.hpp>
#include <Tools/TerrainHistory.hpp>
#include <Tools/TerrainPaintClearance.hpp>
#include <Tools/TerrainSnapshotCommand.hpp>
#include <Tools/WorldAuthoring.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/BakeFingerprint.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Serialization/ComponentReflectionCodec.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Geometry/MeshRenderer.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Water/Surface/WaterSurfaceQuery.hpp>
#include <Engine/Scene/Water/Waterfall/Waterfall.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Geometry/MeshBuilder.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <cmath>
#include <filesystem>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>

namespace fbzz::editor {

using namespace terrain_ops;

namespace {

float HabitatTransition(float value, float low, float high, float fade)
{
    const float edge = (std::min)(low > 0.0f ? value - low : std::numeric_limits<float>::infinity(),
        high > 0.0f ? high - value : std::numeric_limits<float>::infinity());
    if (fade == 0.0f) {
        return edge >= 0.0f ? 1.0f : 0.0f;
    }
    const float t = std::clamp(edge / fade, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

bool PrepareTerrainHabitat(const OpArgs& args, scene::Scene& world, const scene::GameObject& owner, std::span<const TerrainAnalysisSurface> surfaces,
    std::function<float(const math::Vector3&)>& weight)
{
    TerrainHabitatSettings habitat;
    habitat.patchScale = args.GetFloat("patchScale");
    habitat.patchMin = args.GetFloat("patchMin");
    habitat.patchMax = args.GetFloat("patchMax", 1.0f);
    habitat.seed = args.GetInt("patchSeed", 1);
    habitat.avoidWater = args.GetBool("avoidWater");
    habitat.pathLayer = args.GetInt("pathLayer", -1);
    habitat.water = {args.GetFloat("waterMin"), args.GetFloat("waterMax"), args.GetFloat("waterFade", 8.0f)};
    habitat.path = {args.GetFloat("pathMin"), args.GetFloat("pathMax"), args.GetFloat("pathFade", 8.0f)};
    const auto validBand = [](const TerrainHabitatBand& band) {
        return std::isfinite(band.minimum) && std::isfinite(band.maximum) && std::isfinite(band.fade)
            && (band.maximum == 0.0f || band.maximum >= band.minimum);
    };
    const auto& target = surfaces.front();
    // パッチノイズと、水域や通路からの距離条件をそれぞれ検査する。
    const bool validPatchNoise = std::isfinite(habitat.patchScale) && std::isfinite(habitat.patchMin)
        && std::isfinite(habitat.patchMax) && habitat.patchMin <= habitat.patchMax && habitat.seed >= 0;
    if (!validPatchNoise) {
        return false;
    }
    if (!validBand(habitat.water) || !validBand(habitat.path)) {
        return false;
    }
    if (habitat.pathLayer < -1 || habitat.pathLayer >= target.terrain->LayerCount()) {
        return false;
    }

    const auto search = [](const TerrainHabitatBand& band) { return (std::max)(band.maximum, band.minimum > 0.0f ? band.minimum + band.fade : 0.0f); };
    const float waterSearch = search(habitat.water);
    const float pathSearch = habitat.pathLayer >= 0 ? search(habitat.path) : 0.0f;
    if (habitat.patchScale <= 0.0f && !habitat.avoidWater && waterSearch == 0.0f && pathSearch == 0.0f) {
        return true;
    }

    std::vector<std::pair<const scene::WaterComponent*, const scene::Transform*>> waters;
    if (waterSearch > 0.0f || habitat.avoidWater) {
        for (const auto id : world.GetEntities<scene::WaterComponent>()) {
            const auto* node = world.GetGameObject(id);
            const auto* water = world.GetComponent<scene::WaterComponent>(id);
            if (node && node->activeInHierarchy() && water && water->enabled) {
                waters.emplace_back(water, &node->transform);
            }
        }
        if (waters.size() > 128) {
            return false;
        }
    }
    std::vector<TerrainPaintClearance> clearances;
    if ((!waters.empty() && waterSearch > 0.0f) || pathSearch > 0.0f) {
        TerrainSeamTile tile{};
        if (!ReadSeamTile(owner, tile)) {
            return false;
        }
        const float west = static_cast<float>(tile.x), east = static_cast<float>(tile.East());
        const float north = static_cast<float>(tile.z), south = static_cast<float>(tile.South());
        const std::array<math::Vector3, 4> corners{{{west, 0, north}, {east, 0, north}, {east, 0, south}, {west, 0, south}}};
        const TerrainScatterBrush region{corners, 0.25f, false, true};
        const std::string pathMaterial = pathSearch > 0.0f ? target.terrain->layerMaterials[habitat.pathLayer] : std::string{};
        const auto pathGuid = asset::AssetDatabase::GuidFromRef(pathMaterial);
        for (const auto& surface : surfaces) {
            // 距離を集計する範囲はワールドの XZ 軸に沿うため、各地形の格子も同じ向きに揃っている必要がある。
            const auto& terrain = *surface.terrain;
            const bool validGrid = IsValidTerrainDimension(terrain.columns) && IsValidTerrainDimension(terrain.rows)
                && std::isfinite(terrain.cellSize) && terrain.cellSize > 0.0f
                && terrain.heightData.size() == terrain.VertexCount();
            if (!validGrid || !HasAxisAlignedTerrainAxes(*surface.pose)) {
                return false;
            }

            std::vector<int> layers;
            for (int layer = 0; layer < surface.terrain->LayerCount() && !pathMaterial.empty(); ++layer) {
                const auto& material = surface.terrain->layerMaterials[layer];
                if (material == pathMaterial || (!pathGuid.empty() && asset::AssetDatabase::GuidFromRef(material) == pathGuid)) {
                    layers.push_back(layer);
                }
            }
            clearances.push_back(BuildTerrainPaintClearance(*surface.terrain, *surface.pose, region, layers, waters,
                waterSearch, layers.empty() ? 0.0f : pathSearch, true));
        }
    }
    weight = [habitat, target, waters = std::move(waters), clearances = std::move(clearances), waterSearch, pathSearch](const math::Vector3& point) {
        float density = 1.0f;
        if (habitat.patchScale > 0.0f) {
            const float patch = SampleTerrainPatchNoise(point.x, point.z, habitat.patchScale, static_cast<std::uint32_t>(habitat.seed));
            density = HabitatTransition(patch, habitat.patchMin, habitat.patchMax == 1.0f ? 0.0f : habitat.patchMax, 0.12f);
        }
        if (density == 0.0f) {
            return 0.0f;
        }
        float waterDistance = std::numeric_limits<float>::infinity(), pathDistance = waterDistance;
        for (const auto& [water, pose] : waters) {
            scene::WaterSurfaceHeightSample sample;
            if (scene::TrySampleWaterSurfaceHeightWorld(*water, *pose, point, 0.0f, sample) && sample.insideSurface
                && !sample.excluded && point.y <= sample.position.y + 0.15f) {
                if (habitat.avoidWater) {
                    return 0.0f;
                }
                waterDistance = 0.0f;
                break;
            }
        }
        if (pathSearch > 0.0f) {
            const auto& pose = *target.pose;
            const float x = (point.x - pose.worldPosition.x) / pose.worldScale.x;
            const float z = (point.z - pose.worldPosition.z) / pose.worldScale.z;
            if (SampleTerrainLayerWeight(*target.terrain, x, z, habitat.pathLayer) >= 0.35f) {
                pathDistance = 0.0f;
            }
        }
        for (const auto& clearance : clearances) {
            math::Vector3 nearest;
            if (waterSearch > 0.0f && waterDistance > 0.0f && clearance.NearestWater(point, waterSearch, nearest)) {
                waterDistance = (std::min)(waterDistance, std::hypot(point.x - nearest.x, point.z - nearest.z));
            }
            if (pathSearch > 0.0f && pathDistance > 0.0f) {
                pathDistance = (std::min)(pathDistance, clearance.PathDistance(point, pathSearch));
            }
        }
        return density * HabitatTransition(waterDistance, habitat.water.minimum, habitat.water.maximum, habitat.water.fade)
            * (habitat.pathLayer < 0 ? 1.0f : HabitatTransition(pathDistance, habitat.path.minimum, habitat.path.maximum, habitat.path.fade));
    };
    return true;
}

OpResult RunTerrainMap(OpContext& context, const OpArgs& args, OpKind kind)
{
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    if (!owner || (kind == OpKind::Mutation && context.ctx.IsLocked(owner->GetID()))) {
        return OpResult::Err("NO_TERRAIN", "Select a terrain that can be used for this operation.");
    }
    auto& world = *context.ctx.activeScene;
    scene::FlushWorldTransforms(world);
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveMapSurfaces(world, *owner, args, surfaces)) {
        return OpResult::Err("BAD_TERRAIN_TILES", "Use up to 16 active terrain tiles and include the target tile.");
    }

    const auto channelName = args.GetString("channel", "Density");
    const auto channel = std::find(TERRAIN_MAP_NAMES.begin(), TERRAIN_MAP_NAMES.end(), channelName);
    if (channel == TERRAIN_MAP_NAMES.end()) {
        return OpResult::Err("BAD_CHANNEL", "Unknown terrain map channel.");
    }
    const auto settings = ReadMapSettings(args, *owner);
    const auto mapChannel = static_cast<TerrainMapChannel>(channel - TERRAIN_MAP_NAMES.begin());
    std::function<float(const math::Vector3&)> habitat;
    if (mapChannel == TerrainMapChannel::DENSITY && !PrepareTerrainHabitat(args, world, *owner, surfaces, habitat)) {
        return OpResult::Err("BAD_HABITAT", "Check the patch range, distance bands, path layer and water surface count.");
    }

    auto& terrain = *owner->GetComponent<scene::TerrainComponent>();
    const int layer = args.GetInt("layer", -1);
    if (kind == OpKind::Mutation && (layer < 0 || layer >= terrain.LayerCount())) {
        return OpResult::Err("BAD_LAYER", "Select an existing terrain material layer.");
    }
    std::filesystem::path exportPath;
    if (kind == OpKind::Action) {
        auto requested = args.GetString("path");
        if (requested.empty()) {
            requested = "Assets/Terrain/Maps/" + channelName + "_" + asset::AssetDatabase::GenerateGuid() + ".png";
        }
        exportPath = TerrainAuthoringAssetPath(context.ctx, requested, ".png");
        if (exportPath.empty()) {
            return OpResult::Err("BAD_PATH", "Enter a .png path under the project's Assets folder.");
        }
    }

    TerrainMapRaster raster;
    if (!BuildTerrainMap(surfaces, settings, mapChannel, raster, habitat)) {
        return OpResult::Err("MAP_FAILED", "Check the heightfield, map settings, and positive world-aligned terrain transforms.");
    }
    auto data = OpData::MakeObject();
    data.Set("width", raster.width);
    data.Set("height", raster.height);
    data.Set("tileCount", static_cast<int>(surfaces.size()));
    if (kind == OpKind::Query) {
        constexpr char HEX[] = "0123456789abcdef";
        std::string pixels;
        pixels.reserve(TERRAIN_MAP_PREVIEW_SIZE * TERRAIN_MAP_PREVIEW_SIZE * 2);
        for (int z = 0; z < TERRAIN_MAP_PREVIEW_SIZE; ++z) {
            for (int x = 0; x < TERRAIN_MAP_PREVIEW_SIZE; ++x) {
                const auto value = static_cast<unsigned>(std::lround(255.0f * raster.Sample(
                    static_cast<float>(x) / (TERRAIN_MAP_PREVIEW_SIZE - 1), static_cast<float>(z) / (TERRAIN_MAP_PREVIEW_SIZE - 1))));
                pixels.push_back(HEX[value >> 4]);
                pixels.push_back(HEX[value & 15]);
            }
        }
        data.Set("previewSize", TERRAIN_MAP_PREVIEW_SIZE);
        data.Set("previewGray8Hex", std::move(pixels));
        auto result = OpResult::Data(std::move(data));
        result.message = "Preview generated";
        return result;
    }
    if (kind == OpKind::Action) {
        const auto path = util::path_util::ToUtf8(exportPath);
        scene::TerrainComponent image;
        image.columns = raster.width;
        image.rows = raster.height;
        image.heightData = std::move(raster.pixels);
        if (!scene::SaveHeightMapToFile(path, image, true)) {
            return OpResult::Err("WRITE_FAILED", "Could not save " + path);
        }
        context.ctx.requests.Post(request::RefreshAssetBrowser{});
        const auto guid = asset::AssetDatabase::GuidFromPath(path);
        if (guid.empty()) {
            return OpResult::Err("META_FAILED", "PNG saved but asset metadata could not be created: " + path);
        }
        data.Set("path", NormalizeAssetPath(path));
        data.Set("guid", guid);
        auto result = OpResult::Data(std::move(data));
        result.message = "Saved " + NormalizeAssetPath(path);
        return result;
    }

    auto after = terrain;
    BlendTerrainMap(after, raster, layer, args.GetFloat("strength", 1.0f));
    if (after.splatIndices == terrain.splatIndices && after.splatWeights == terrain.splatWeights) {
        auto result = OpResult::Data(std::move(data));
        result.noChange = true;
        result.message = "Layer weights are unchanged";
        return result;
    }
    auto result = CommitTerrain(context, *owner, std::move(after), "Bake Terrain Map into Layer", false);
    result.data = std::move(data);
    return result;
}

} // namespace

namespace terrain_ops {

OpResult RunTerrainMaterialBake(OpContext& context, const OpArgs& args)
{
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    if (!owner || context.ctx.IsLocked(owner->GetID())) {
        return OpResult::Err("NO_TERRAIN", "Select an editable terrain.");
    }
    auto& world = *context.ctx.activeScene;
    scene::FlushWorldTransforms(world);
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveMapSurfaces(world, *owner, args, surfaces)) {
        return OpResult::Err("BAD_TERRAIN_TILES", "Select up to 16 active terrain tiles.");
    }
    TerrainMaterialBakeSettings settings;
    if (!ReadMaterialRules(args, settings)) {
        return OpResult::Err("BAD_RULES", "Check the material rules and protected layer list.");
    }
    settings.strength = args.GetFloat("strength", settings.strength);
    settings.protectedThreshold = args.GetFloat("protectedThreshold", settings.protectedThreshold);
    const auto maps = ReadMapSettings(args, *owner);
    const auto& terrain = *surfaces.front().terrain;
    TerrainMapRaster protection;
    if (const auto file = args.GetString("protectionMask"); !file.empty()) {
        scene::TerrainComponent image;
        image.columns = std::clamp(terrain.columns, 2, 4097);
        image.rows = std::clamp(terrain.rows, 2, 4097);
        if (!scene::LoadHeightMapFromFile(ResolveTerrainInput(context.ctx, file), image)) {
            return OpResult::Err("BAD_PROTECTION_MASK", "Could not read the material protection mask.");
        }
        protection = {image.columns, image.rows, std::move(image.heightData)};
        settings.protection = &protection;
    }
    auto after = terrain;
    if (!BakeTerrainMaterials(after, surfaces, maps, settings)) {
        return OpResult::Err("MATERIAL_BAKE_FAILED", "Check the layer indices, map settings and terrain transform.");
    }
    if (after.splatIndices == terrain.splatIndices && after.splatWeights == terrain.splatWeights) {
        auto result = OpResult::Ok();
        result.noChange = true;
        result.message = "Layer weights are unchanged";
        return result;
    }
    return CommitTerrain(context, *owner, std::move(after), "Bake Terrain Material Rules", false);
}

void AddTerrainFlowParameters(EditorOperator& op, float defaultSize)
{
    op.params.push_back(TerrainParameter("terrainTiles", OpParamType::Data, "Explicit tile GUIDs including the target, up to 16", OpData{}));
    op.params.push_back(TerrainParameter("includeNeighbors", OpParamType::Bool, "Use connected terrain tiles when no list is supplied", true));
    auto center = TerrainParameter("flowCenter", OpParamType::Vec3, "World XZ center; omit to use the target center");
    center.required = false;
    op.params.push_back(std::move(center));
    AddRuleRange(op, "flowSize", "Detailed flow region side in world metres; 0 uses regional flow", defaultSize, 0.0f, 100000.0f);
}

void AddTerrainMapSamplingParameters(EditorOperator& op)
{
    auto resolution = TerrainParameter("resolution", OpParamType::Int, "Maximum output samples per axis", 257);
    resolution.hasRange = true;
    resolution.minValue = 2.0f;
    resolution.maxValue = 513.0f;
    op.params.push_back(std::move(resolution));
    const TerrainMapSettings defaults;
    AddRuleRange(op, "radius", "Relief sampling radius in world metres", defaults.radius, 0.25f, 1000.0f);
    AddRuleRange(op, "flowFullArea", "Additional contributing area in m² for white", defaults.flowFullArea, 1.0f, 1.0e12f);
}

void RegisterTerrainMapOperators(OperatorRegistry& registry)
{
    auto bake = TerrainMutation("terrain.maps.bake", "Bake Terrain Map into Layer");
    bake.desc = "Blend a terrain shape or density map into an existing layer.";
    auto channel = TerrainParameter("channel", OpParamType::String, "Map channel", std::string("Density"));
    channel.enumValues.assign(TERRAIN_MAP_NAMES.begin(), TERRAIN_MAP_NAMES.end());
    bake.params.push_back(std::move(channel));
    AddTerrainFlowParameters(bake, 0.0f);
    AddTerrainMapSamplingParameters(bake);
    const TerrainMapSettings defaults;
    AddRuleRange(bake, "density", "Maximum density", defaults.density, 0.0f, 1.0f);
    for (std::size_t i = 0; i < defaults.preferences.size(); ++i) {
        AddRuleRange(bake, TERRAIN_MAP_NAMES[i], "Density preference: negative favors black, positive favors white", defaults.preferences[i], -1.0f, 1.0f);
    }
    AddRuleRange(bake, "patchScale", "Habitat patch scale in world metres; 0 disables it", 0.0f, 0.0f, 2048.0f);
    AddRuleRange(bake, "patchMin", "Lowest accepted patch value", 0.0f, 0.0f, 1.0f);
    AddRuleRange(bake, "patchMax", "Highest accepted patch value", 1.0f, 0.0f, 1.0f);
    bake.params.push_back(TerrainParameter("patchSeed", OpParamType::Int, "World-aligned habitat seed", 1));
    bake.params.push_back(TerrainParameter("avoidWater", OpParamType::Bool, "Reject submerged samples", false));
    bake.params.push_back(TerrainParameter("pathLayer", OpParamType::Int, "Painted road/trail layer, or -1", -1));
    for (const auto* name : {"waterMin", "pathMin"}) {
        AddRuleRange(bake, name, "Minimum distance in world metres", 0.0f, 0.0f, 1000.0f);
    }
    for (const auto* name : {"waterMax", "pathMax"}) {
        AddRuleRange(bake, name, "Maximum distance in world metres; 0 leaves it open", 0.0f, 0.0f, 1000.0f);
    }
    for (const auto* name : {"waterFade", "pathFade"}) {
        AddRuleRange(bake, name, "Distance band transition width in world metres", 8.0f, 0.0f, 500.0f);
    }

    auto preview = bake;
    preview.id = "terrain.maps.preview";
    preview.label = "Preview Terrain Map";
    preview.desc = "Return a 48 by 48 grayscale thumbnail as row-major Gray8 hex.";
    preview.kind = OpKind::Query;
    preview.undoLabel.clear();
    preview.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainMap(context, args, OpKind::Query); };
    registry.Register(std::move(preview));

    auto exportMap = bake;
    exportMap.id = "terrain.maps.export";
    exportMap.label = "Export Terrain Map PNG";
    exportMap.desc = "Write the selected map to a linear 16-bit grayscale PNG under project Assets.";
    exportMap.kind = OpKind::Action;
    exportMap.undoLabel.clear();
    exportMap.params.push_back(TerrainParameter("path", OpParamType::String, "Assets-relative .png path; empty creates a unique path", std::string{}));
    exportMap.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainMap(context, args, OpKind::Action); };
    registry.Register(std::move(exportMap));

    bake.params.push_back(TerrainParameter("layer", OpParamType::Int, "Existing material layer index"));
    AddRuleRange(bake, "strength", "Blend strength", 1.0f, 0.0f, 1.0f);
    bake.exec = [](OpContext& context, const OpArgs& args) { return RunTerrainMap(context, args, OpKind::Mutation); };
    registry.Register(std::move(bake));
}

} // namespace terrain_ops

} // namespace fbzz::editor
