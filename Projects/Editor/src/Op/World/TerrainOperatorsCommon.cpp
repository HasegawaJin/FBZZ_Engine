/// @file    TerrainOperatorsCommon.cpp
/// @brief   Terrain Operator が共有する対象解決・パラメーター宣言・Undo 付きコミットの実体。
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

namespace terrain_ops {

scene::GameObject* ResolveTerrainNode(const OpContext& context, const std::string& nodeId)
{
    if (context.ctx.activeScene == nullptr) {
        return nullptr;
    }
    if (nodeId.empty()) {
        return context.ctx.GetSelectedGO();
    }
    return context.ctx.activeScene->FindByGuid(nodeId);
}

bool IsValidTerrainDimension(int value)
{
    // Inspector と同じ上限に揃え、Undo と GPU 再構築の巨大な一時確保を防ぐ。
    return value >= 2 && value <= 4097;
}

OpParam TerrainParameter(std::string name, OpParamType type, std::string description, OpValue defaultValue)
{
    OpParam param;
    param.name = std::move(name);
    param.type = type;
    param.desc = std::move(description);
    param.required = std::holds_alternative<std::monostate>(defaultValue);
    param.defaultValue = std::move(defaultValue);
    return param;
}

void AddRuleRange(EditorOperator& op, const char* name, const char* description,
    float initial, float minimum, float maximum)
{
    auto param = TerrainParameter(name, OpParamType::Float, description, initial);
    param.hasRange = true;
    param.minValue = minimum;
    param.maxValue = maximum;
    op.params.push_back(std::move(param));
}

EditorOperator TerrainMutation(const char* id, const char* label)
{
    EditorOperator op;
    op.id = id;
    op.label = label;
    op.category = "Terrain";
    op.kind = OpKind::Mutation;
    op.undoLabel = label;
    op.params = {TerrainParameter("node", OpParamType::NodeId, "Target terrain. Defaults to the selected one.", std::string{})};
    op.poll = [](const OpContext& context, const OpArgs& args) {
        if (context.ctx.playMode && context.ctx.playMode->GetState() != PlayState::Editor) {
            return false;
        }
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        return go && go->GetComponent<scene::TerrainComponent>();
    };
    return op;
}

std::string ResolveTerrainInput(const EditorContext& context, const std::string& path)
{
    if (path.empty()) {
        return {};
    }
    const auto projectPath = ToProjectAssetDiskPath(context.projectRoot, path);
    std::error_code error;
    if (!projectPath.empty() && std::filesystem::is_regular_file(util::path_util::FromUtf8(projectPath), error)) {
        return projectPath;
    }
    // SDKの共有素材も通常のアセット解決規則で読み、編集結果はプロジェクト側へ保存する。
    return asset::AssetManager::ResolveAssetPath(path);
}

OpResult CommitTerrain(OpContext& context, scene::GameObject& go, scene::TerrainComponent after, const char* label, bool geometry)
{
    auto& terrain = *go.GetComponent<scene::TerrainComponent>();
    OpResult result;
    std::vector<scene::WorldCellBounds> pcgBounds;
    CollectTerrainPcgBounds(go, terrain, after, pcgBounds);
    auto command = MakeTerrainSnapshotCommand(context.ctx, go.instanceId, terrain, after, label, geometry);
    ApplyTerrainAuthoringSnapshot(terrain, after, geometry);
    result.command = RefreshTerrainPcg(context, pcgBounds, std::move(command));
    if (context.ctx.markSceneDirty) {
        context.ctx.markSceneDirty();
    }
    result.message = label;
    return result;
}

bool ResolveMapSurfaces(scene::Scene& world, const scene::GameObject& owner, const OpArgs& args,
    std::vector<TerrainAnalysisSurface>& surfaces)
{
    const auto* tiles = args.GetData("terrainTiles");
    if (!ResolveTerrainAnalysisSurfaces(world, &owner, tiles, surfaces)) {
        return false;
    }
    if (tiles && !tiles->IsNull()) {
        const auto target = std::find_if(surfaces.begin(), surfaces.end(), [&](const auto& surface) { return surface.pose == &owner.transform; });
        if (target == surfaces.end()) {
            return false;
        }
        std::iter_swap(surfaces.begin(), target);
        return true;
    }
    if (!args.GetBool("includeNeighbors", true)) {
        return true;
    }

    TerrainSeamTile first{};
    if (!ReadSeamTile(owner, first)) {
        return false;
    }
    std::vector<TerrainSeamTile> connected{first};
    struct Candidate {
        TerrainSeamTile tile; ///< 接続先の候補のタイル。
        const scene::Transform* pose; ///< タイルのワールド姿勢。所有しない。
    };
    std::vector<Candidate> candidates;
    for (const auto id : world.GetEntities<scene::TerrainComponent>()) {
        const auto* node = world.GetGameObject(id);
        TerrainSeamTile tile{};
        if (node && node != &owner && ReadSeamTile(*node, tile)) {
            candidates.push_back({tile, &node->transform});
        }
    }
    for (std::size_t i = 0; i < connected.size(); ++i) {
        for (auto& candidate : candidates) {
            if (!candidate.pose || !FindTerrainSeam(connected[i], candidate.tile)) {
                continue;
            }
            if (surfaces.size() == 16) {
                return false;
            }
            connected.push_back(candidate.tile);
            surfaces.push_back({candidate.tile.terrain, candidate.pose});
            candidate.pose = nullptr;
        }
    }
    return true;
}

std::filesystem::path TerrainAuthoringAssetPath(const EditorContext& context, const std::string& requested, std::string_view suffix,
    bool allowAbsolute)
{
    if (context.projectRoot.empty()) {
        return {};
    }
    const auto path = util::path_util::FromUtf8(requested);
    if ((!allowAbsolute && path.has_root_path()) || !util::path_util::ToUtf8(path.filename()).ends_with(suffix)) {
        return {};
    }
    const auto project = util::path_util::FromUtf8(context.projectRoot);
    std::error_code error;
    const auto root = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(project), error);
    if (error) {
        return {};
    }
    const auto output = std::filesystem::weakly_canonical(project / path, error);
    if (error) {
        return {};
    }
    const auto relative = output.lexically_relative(root);
    return relative.empty() || relative.is_absolute() || *relative.begin() == ".." ? std::filesystem::path{} : output;
}

TerrainFlowRegion ReadFlowRegion(const OpArgs& args, const scene::GameObject& owner, float sizeDefault)
{
    const auto& terrain = *owner.GetScene()->GetComponent<scene::TerrainComponent>(owner.GetID());
    const auto& pose = owner.transform;
    const auto center = pose.worldPosition + math::Vector3{(terrain.columns - 1) * terrain.cellSize * pose.worldScale.x * 0.5f,
        0.0f, (terrain.rows - 1) * terrain.cellSize * pose.worldScale.z * 0.5f};
    return {args.GetVec3("flowCenter", center), args.GetFloat("flowSize", sizeDefault)};
}

TerrainMapSettings ReadMapSettings(const OpArgs& args, const scene::GameObject& owner)
{
    TerrainMapSettings settings;
    settings.resolution = args.GetInt("resolution", settings.resolution);
    settings.radius = args.GetFloat("radius", settings.radius);
    settings.flowFullArea = args.GetFloat("flowFullArea", settings.flowFullArea);
    settings.density = args.GetFloat("density", settings.density);
    for (std::size_t i = 0; i < settings.preferences.size(); ++i) {
        settings.preferences[i] = args.GetFloat(TERRAIN_MAP_NAMES[i], settings.preferences[i]);
    }
    settings.flowRegion = ReadFlowRegion(args, owner);
    return settings;
}

bool ReadMaterialRules(const OpArgs& args, TerrainMaterialBakeSettings& settings)
{
    const auto* rules = args.GetData("rules");
    if (!rules || !rules->IsArray() || rules->AsArray().empty() || rules->AsArray().size() > 8) {
        return false;
    }
    const auto number = [](const OpData& data, float& value) {
        if (data.IsInt()) {
            value = static_cast<float>(data.AsInt64());
            return true;
        }
        return data.TryGetFloat(value);
    };
    for (const auto& item : rules->AsArray()) {
        TerrainMaterialRule rule;
        const auto* layer = item.Find("layer");
        if (!layer || !layer->TryGetInt32(rule.layer)) {
            return false;
        }
        if (const auto* value = item.Find("weight"); value && !number(*value, rule.weight)) {
            return false;
        }
        if (const auto* preferences = item.Find("preferences")) {
            if (!preferences->IsArray() || preferences->AsArray().size() != rule.preferences.size()) {
                return false;
            }
            for (std::size_t i = 0; i < rule.preferences.size(); ++i)
                if (!number(preferences->AsArray()[i], rule.preferences[i])) {
                    return false;
                }
        }
        settings.rules.push_back(rule);
    }
    if (const auto* protectedLayers = args.GetData("protectedLayers"); protectedLayers && !protectedLayers->IsNull()) {
        if (!protectedLayers->IsArray() || protectedLayers->AsArray().size() > 8) {
            return false;
        }
        for (const auto& value : protectedLayers->AsArray()) {
            int layer = -1;
            if (!value.TryGetInt32(layer) || std::find(settings.protectedLayers.begin(), settings.protectedLayers.end(), layer) != settings.protectedLayers.end()) {
                return false;
            }
            settings.protectedLayers.push_back(layer);
        }
    }
    return true;
}

} // namespace terrain_ops

} // namespace fbzz::editor
