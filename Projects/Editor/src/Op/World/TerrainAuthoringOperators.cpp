/// @file    TerrainAuthoringOperators.cpp
/// @brief   Terrain の編集系 Operator (川床掘削・継ぎ目・起伏・ハイトマップ・バイオーム・レイヤーマスク・リサイズ)。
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

struct TerrainHeightHistoryCache {
    struct Snapshots {
        std::weak_ptr<const TerrainHistorySnapshot> before, after; ///< 編集前後のスナップショット。弱参照で保持し、他で解放されれば失う。
    };
    std::uint64_t generation = 0; ///< キャッシュを作ったシーンのレンダー世代。変わったら破棄する。
    std::unordered_map<std::uint64_t, Snapshots> byLifetime; ///< 地形コンポーネントの寿命ごとのスナップショット。
};

OpResult CommitTerrainHeightEdit(OpContext& context, scene::GameObject& owner, TerrainHeightEdit edit,
    const char* label, TerrainHeightHistoryCache& cache)
{
    OpResult result;
    result.message = label;
    if (edit.vertices.empty()) {
        result.noChange = true;
        return result;
    }

    struct History {
        std::shared_ptr<const TerrainHistorySnapshot> expected, alternate; ///< Undo 側と Redo 側の期待するスナップショット。
        TerrainHeightEdit edit; ///< 適用する高さの編集。
    };
    auto& terrain = *owner.GetComponent<scene::TerrainComponent>();
    auto* world = owner.GetScene();
    const auto generation = world->GetRenderSceneGeneration();
    const auto lifetime = world->GetComponentLifetime<scene::TerrainComponent>(owner.GetID());
    std::shared_ptr<History> history;
    {
        FBZZ_PROFILE_SCOPE("TerrainAuthoring::CaptureHeightEdit");
        if (cache.generation != generation) {
            cache.byLifetime.clear();
            cache.generation = generation;
        }
        std::erase_if(cache.byLifetime, [](const auto& entry) {
            return entry.second.before.expired() && entry.second.after.expired();
        });
        auto& saved = cache.byLifetime[lifetime];
        const auto previous = saved.after.lock();
        const auto other = saved.before.lock();
        auto before = std::make_shared<TerrainHistorySnapshot>(terrain, lifetime, previous.get(), other.get());
        auto after = std::make_shared<TerrainHistorySnapshot>(*before);
        after->heights.Apply(edit.vertices, [](const auto& vertex) { return vertex.normalizedHeight; });
        saved = {before, after};
        history = std::make_shared<History>(std::move(before), std::move(after), std::move(edit));
    }
    const auto swapHeights = [history](scene::TerrainComponent& target) {
        for (auto& vertex : history->edit.vertices) {
            std::swap(target.heightData[vertex.index], vertex.normalizedHeight);
        }
        std::swap(history->expected, history->alternate);
        target.RequestHeightPreview(history->edit.region);
        target.colliderDirty = true;
    };
    auto* editor = &context.ctx;
    auto transition = [editor, world, generation, lifetime, id = owner.instanceId, history, swapHeights](std::string& reason) {
        if (editor->activeScene != world || world->GetRenderSceneGeneration() != generation) {
            reason = "The terrain edit scene changed.";
            return false;
        }
        auto* object = world->FindByGuid(id);
        auto* target = object ? object->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!target || world->GetComponentLifetime<scene::TerrainComponent>(object->GetID()) != lifetime
            || !history->expected->Matches(*target)) {
            reason = "The terrain edit target changed.";
            return false;
        }
        swapHeights(*target);
        if (editor->markSceneDirty) {
            editor->markSceneDirty();
        }
        reason.clear();
        return true;
    };
    auto command = std::make_unique<CheckedLambdaCommand>(label, transition, transition);
    swapHeights(terrain);
    std::vector<scene::WorldCellBounds> pcgBounds;
    CollectTerrainPcgBounds(owner, terrain, history->edit.region, pcgBounds);
    result.command = RefreshTerrainPcg(context, pcgBounds, std::move(command));
    if (editor->markSceneDirty) {
        editor->markSceneDirty();
    }
    return result;
}

} // namespace

namespace terrain_ops {

void RegisterTerrainAuthoringOperators(OperatorRegistry& registry)
{
    const auto heightHistory = std::make_shared<TerrainHeightHistoryCache>();
    auto carve = TerrainMutation("terrain.river.carve", "Carve Terrain River Bed");
    carve.desc = "Shapes the riverbed and banks along an existing Spline River.";
    carve.params[0] = TerrainParameter("node", OpParamType::NodeId, "Target river. Defaults to the selected one.", std::string{});
    carve.params.push_back(TerrainParameter("terrain", OpParamType::NodeId, "GUID of the Terrain to carve"));
    carve.poll = [](const OpContext& context, const OpArgs& args) {
        if (context.ctx.playMode && context.ctx.playMode->GetState() != PlayState::Editor) {
            return false;
        }
        auto* river = ResolveTerrainNode(context, args.GetString("node"));
        auto* terrain = ResolveTerrainNode(context, args.GetString("terrain"));
        return river && river->GetComponent<scene::WaterComponent>()
            && terrain && terrain->GetComponent<scene::TerrainComponent>();
    };
    const TerrainRiverCarveSettings carveDefaults;
    AddRuleRange(carve, "bankWidth", "Width shaped outside the water surface [m]", carveDefaults.bankWidth, 0.0f, 512.0f);
    AddRuleRange(carve, "bankRise", "Height from the water surface to the shoulder [m]", carveDefaults.bankRise, 0.0f, 100.0f);
    AddRuleRange(carve, "endFade", "Length over which carving is weakened at both ends [m]", carveDefaults.endFade, 0.0f, 512.0f);
    AddRuleRange(carve, "maxCut", "Maximum cut depth of the carving [m]", carveDefaults.maxCut, 0.01f, 1000.0f);
    carve.params.push_back(TerrainParameter("bankLayer", OpParamType::Int, "Existing layer to paint on the banks. -1 disables", carveDefaults.bankLayer));
    carve.params.push_back(TerrainParameter("protectedLayer", OpParamType::Int,
        "Existing layer, such as a road, protected from carving and painting. -1 disables", carveDefaults.protectedLayer));
    auto carvePreview = carve;
    carvePreview.id = "terrain.river.carve.preview";
    carvePreview.label = "Preview Terrain River Bed";
    carvePreview.kind = OpKind::Query;
    carvePreview.undoLabel.clear();
    carvePreview.exec = [](OpContext& context, const OpArgs& args) { return CarveTerrainRiver(context, args, true); };
    carve.exec = [](OpContext& context, const OpArgs& args) { return CarveTerrainRiver(context, args, false); };
    registry.Register(std::move(carvePreview));
    registry.Register(std::move(carve));

    auto blendSeam = TerrainMutation("terrain.seam.blend", "Blend Terrain Seam");
    blendSeam.desc = "Keeps the shared edge and blends the inside of the selected terrain into the neighboring slope.";
    blendSeam.params.push_back(TerrainParameter("neighbor", OpParamType::NodeId, "GUID of the adjacent reference terrain"));
    auto rows = TerrainParameter("blendRows", OpParamType::Int, "Number of inner rows over which the correction spreads", 6);
    rows.hasRange = true;
    rows.minValue = 1.0f;
    rows.maxValue = 64.0f;
    blendSeam.params.push_back(std::move(rows));
    AddRuleRange(blendSeam, "strength", "Blend strength", 1.0f, 0.0f, 1.0f);
    AddRuleRange(blendSeam, "maxCorrection", "Max height correction [m]", 8.0f, 0.0f, 1000.0f);
    blendSeam.exec = BlendTerrainSeam;
    registry.Register(std::move(blendSeam));

    auto ridge = TerrainMutation("terrain.relief.sculpt", "Sculpt Terrain Ridge or Valley");
    ridge.desc = "Adds a ridge or valley by specifying the axis, bend and left/right foot widths. The ends and feet blend smoothly into the existing terrain.";
    ridge.params.push_back(TerrainParameter("start", OpParamType::Vec3, "World XZ of the start point"));
    ridge.params.push_back(TerrainParameter("end", OpParamType::Vec3, "World XZ of the end point"));
    const TerrainRidgeSettings defaults;
    AddRuleRange(ridge, "height", "Height increment [m]. Negative makes a valley", defaults.height, -10000.0f, 10000.0f);
    AddRuleRange(ridge, "leftWidth", "Foot width on the left [m]", defaults.leftWidth, 0.25f, 10000.0f);
    AddRuleRange(ridge, "rightWidth", "Foot width on the right [m]", defaults.rightWidth, 0.25f, 10000.0f);
    AddRuleRange(ridge, "bend", "Leftward bend at the center [m]", defaults.bend, -10000.0f, 10000.0f);
    AddRuleRange(ridge, "peakAlong", "Peak position along the axis [0.1,0.9]", defaults.peakAlong, 0.1f, 0.9f);
    ridge.exec = [defaults, heightHistory](OpContext& context, const OpArgs& args) {
        auto* owner = ResolveTerrainNode(context, args.GetString("node"));
        auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || !terrain->enabled || !owner->activeInHierarchy() || context.ctx.IsLocked(owner->GetID())) {
            return OpResult::Err("NO_TERRAIN", "Specify an editable, valid Terrain.");
        }
        scene::FlushWorldTransforms(*context.ctx.activeScene);
        const TerrainRidgeSettings settings{args.GetVec3("start"), args.GetVec3("end"),
            args.GetFloat("height", defaults.height), args.GetFloat("leftWidth", defaults.leftWidth),
            args.GetFloat("rightWidth", defaults.rightWidth), args.GetFloat("bend", defaults.bend),
            args.GetFloat("peakAlong", defaults.peakAlong)};
        TerrainHeightEdit edit;
        if (!PlanTerrainRidge(*terrain, owner->transform, settings, edit)) {
            return OpResult::Err("BAD_RELIEF", "Check the ridge dimensions, the terrain transform and the edit budget.");
        }
        return CommitTerrainHeightEdit(context, *owner, std::move(edit), "Sculpt Terrain Ridge or Valley", *heightHistory);
    };
    registry.Register(std::move(ridge));

    auto massif = TerrainMutation("terrain.relief.massif", "Sculpt Mountain Ridges and Valleys");
    massif.desc = "Extends branch ridges to the left and right of a main ridge and shapes the valleys between them.";
    massif.params.push_back(TerrainParameter("start", OpParamType::Vec3, "World XZ of the main ridge start"));
    massif.params.push_back(TerrainParameter("end", OpParamType::Vec3, "World XZ of the main ridge end"));
    massif.params.push_back(TerrainParameter("branchesPerSide", OpParamType::Int, "Number of branch ridges per slope. 2-4", 3));
    massif.params.push_back(TerrainParameter("seed", OpParamType::Int, "Non-negative seed for branch ridges and erosion", 1));
    AddRuleRange(massif, "height", "Height increment of the main ridge [m]", 65.0f, 0.1f, 10000.0f);
    AddRuleRange(massif, "leftWidth", "Spread of the left slope [m]", 95.0f, 4.0f, 4000.0f);
    AddRuleRange(massif, "rightWidth", "Spread of the right slope [m]", 60.0f, 4.0f, 4000.0f);
    AddRuleRange(massif, "bend", "Bend at the center of the main ridge [m]", 0.0f, -4000.0f, 4000.0f);
    AddRuleRange(massif, "erosion", "Strength of valley water erosion. 0 disables", 0.35f, 0.0f, 1.0f);
    massif.exec = [](OpContext& context, const OpArgs& args) {
        auto* owner = ResolveTerrainNode(context, args.GetString("node"));
        const auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || !terrain->enabled || !owner->activeInHierarchy() || context.ctx.IsLocked(owner->GetID())) {
            return OpResult::Err("NO_TERRAIN", "Specify an editable Terrain.");
        }
        const int seed = args.GetInt("seed", 1);
        if (seed < 0) {
            return OpResult::Err("BAD_SEED", "Specify a non-negative seed.");
        }
        scene::FlushWorldTransforms(*context.ctx.activeScene);
        TerrainMassifSettings settings;
        settings.spine = {args.GetVec3("start"), args.GetVec3("end"), args.GetFloat("height", 65.0f),
            args.GetFloat("leftWidth", 95.0f), args.GetFloat("rightWidth", 60.0f), args.GetFloat("bend")};
        settings.branchesPerSide = args.GetInt("branchesPerSide", settings.branchesPerSide);
        settings.seed = static_cast<std::uint32_t>(seed);
        settings.erosion = args.GetFloat("erosion", settings.erosion);
        auto after = *terrain;
        if (!SculptTerrainMassif(after, owner->transform, settings)) {
            return OpResult::Err("BAD_MASSIF", "Check the main ridge length, the foot widths, the terrain transform and the edit range.");
        }
        if (after.heightData == terrain->heightData) {
            auto result = OpResult::Ok();
            result.noChange = true;
            return result;
        }
        return CommitTerrain(context, *owner, std::move(after), "Sculpt Mountain Ridges and Valleys");
    };
    registry.Register(std::move(massif));

    auto alpine = TerrainMutation("terrain.alpine.setup", "Alpine Starter");
    alpine.desc = "Loads the bundled HeightMap at 513 vertices, 4 m grid and 640 m height, and sets up grass, rock and snow.";
    alpine.caution = "Replaces the height, dimensions, material layers and paint of the target terrain. Holes are kept where they overlap. Undoable.";
    alpine.params.push_back(TerrainParameter("path", OpParamType::String, "Empty uses the bundled AlpineRange. Can be replaced with another HeightMap", std::string{}));
    alpine.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "There is no target terrain.");
        }
        const char* materialPaths[] = {"Assets/Terrain/Alpine/Grass.mat", "Assets/Terrain/Alpine/Rock.mat", "Assets/Terrain/Alpine/Snow.mat"};
        for (const char* material : materialPaths) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(util::path_util::FromUtf8(ResolveTerrainInput(context.ctx, material)), error)) {
                return OpResult::Err("MISSING_ASSETS", "Publish an SDK that contains the Alpine assets, or copy Assets/Terrain/Alpine into the project.");
            }
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        after.Resize(513, 513);
        after.cellSize = 4.0f;
        after.maxHeight = 640.0f;
        auto path = args.GetString("path");
        if (path.empty()) {
            path = "Assets/Terrain/Alpine/AlpineRange_Height16.png";
        }
        if (!scene::LoadHeightMapFromFile(ResolveTerrainInput(context.ctx, path), after, true)) {
            return OpResult::Err("IMPORT_FAILED", "Cannot load the Alpine HeightMap. The terrain is unchanged.");
        }
        after.layerMaterials = {
            "guid:c1e517a39c8257bd81be5f88fdef2de8|Assets/Terrain/Alpine/Grass.mat",
            "guid:aaa2d58a9d655d1cb84ff5afcc0ff855|Assets/Terrain/Alpine/Rock.mat",
            "guid:cddccaae2812585a831e6439a2a0d14f|Assets/Terrain/Alpine/Snow.mat"};
        TerrainBiomeSettings settings;
        settings.snowHeight += go->transform.worldPosition.y;
        if (!BakeTerrainBiome(after, go->transform, settings)) {
            return OpResult::Err("BAD_TERRAIN", "The terrain transform or height is invalid.");
        }
        after.RequestMaterialRebuild();
        return CommitTerrain(context, *go, std::move(after), "Alpine Starter");
    };
    registry.Register(std::move(alpine));

    auto import = TerrainMutation("terrain.heightmap.import", "Import Terrain Heightmap");
    import.desc = "Imports a linear height image. Optional size settings and the image are committed in the same Undo.";
    import.params.push_back(TerrainParameter("path", OpParamType::String, "Path or GUID of a PNG / TGA / DDS"));
    import.params.push_back(TerrainParameter("unipolar", OpParamType::Bool, "Black becomes height 0. If false, gray becomes 0", true));
    import.params.push_back(TerrainParameter("columns", OpParamType::Int, "X vertex count 2-4097. 0 keeps the current value", 0));
    import.params.push_back(TerrainParameter("rows", OpParamType::Int, "Z vertex count 2-4097. 0 keeps the current value", 0));
    import.params.push_back(TerrainParameter("cellSize", OpParamType::Float, "Grid spacing [m]. 0 keeps the current value", 0.0f));
    import.params.push_back(TerrainParameter("maxHeight", OpParamType::Float, "Height of white [m]. 0 keeps the current value", 0.0f));
    import.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "There is no target terrain.");
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        const int columns = args.GetInt("columns", 0);
        const int rows = args.GetInt("rows", 0);
        const float cellSize = args.GetFloat("cellSize", 0.0f);
        const float maxHeight = args.GetFloat("maxHeight", 0.0f);
        // 0 は既存値を維持する指定。変更する寸法と尺度だけを範囲内に制限する。
        constexpr char INVALID_IMPORT_SIZE[] = "The range of dimensions, grid spacing or height is invalid.";
        if ((columns && !IsValidTerrainDimension(columns)) || (rows && !IsValidTerrainDimension(rows))) {
            return OpResult::Err("BAD_ARG", INVALID_IMPORT_SIZE);
        }
        const auto validScaleArgument = [](float value) {
            return std::isfinite(value) && value >= 0.0f && value <= 100000.0f;
        };
        if (!validScaleArgument(cellSize) || !validScaleArgument(maxHeight)) {
            return OpResult::Err("BAD_ARG", INVALID_IMPORT_SIZE);
        }

        const int nextColumns = columns ? columns : after.columns;
        const int nextRows = rows ? rows : after.rows;
        if (!IsValidTerrainDimension(nextColumns) || !IsValidTerrainDimension(nextRows)) {
            return OpResult::Err("BAD_ARG", "Specify the terrain vertex count in the range 2-4097.");
        }
        if (cellSize) {
            after.cellSize = cellSize;
        }
        if (maxHeight) {
            after.maxHeight = maxHeight;
        }
        if (!std::isfinite(after.cellSize) || after.cellSize <= 0.0f || !std::isfinite(after.maxHeight) || after.maxHeight <= 0.0f) {
            return OpResult::Err("BAD_ARG", "The terrain grid spacing and height must be positive finite values.");
        }
        if (after.columns != nextColumns || after.rows != nextRows) {
            after.Resize(nextColumns, nextRows);
        }
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, after, args.GetBool("unipolar", true))) {
            return OpResult::Err("IMPORT_FAILED", "Cannot load the height image. The terrain is unchanged.");
        }
        return CommitTerrain(context, *go, std::move(after), "Import Terrain Heightmap");
    };
    registry.Register(std::move(import));

    auto stamp = TerrainMutation("terrain.heightmap.stamp", "Stamp Terrain Heightmap");
    stamp.desc = "Stamps a height image once onto a rectangular area of the target terrain. Heights, materials and holes outside the area are kept.";
    stamp.params.push_back(TerrainParameter("path", OpParamType::String, "Path or GUID of a PNG / TGA / DDS"));
    stamp.params.push_back(TerrainParameter("center", OpParamType::Vec3, "World position of the stamp center [m]"));
    stamp.params.push_back(TerrainParameter("width", OpParamType::Float, "Terrain-local X width [m], greater than 0 and at most 100000", 20.0f));
    stamp.params.push_back(TerrainParameter("depth", OpParamType::Float, "Terrain-local Z width [m], greater than 0 and at most 100000", 20.0f));
    stamp.params.push_back(TerrainParameter("rotation", OpParamType::Float, "Rotation about the terrain-local +Y axis [degrees]", 0.0f));
    stamp.params.push_back(TerrainParameter("heightScale", OpParamType::Float, "Terrain-local height multiplied by the image value [m]. Negative flips it upside down", 10.0f));
    stamp.params.push_back(TerrainParameter("heightOffset", OpParamType::Float, "Terrain-local base height [m]. For add, the amount to add", 0.0f));
    stamp.params.push_back(TerrainParameter("strength", OpParamType::Float, "Blend strength of a single stamp [0,1], time independent", 1.0f));
    stamp.params.push_back(TerrainParameter("edgeFade", OpParamType::Float, "UV width of the fade inward from each edge [0,0.5]", 0.1f));
    stamp.params.push_back(TerrainParameter("unipolar", OpParamType::Bool, "Black is 0 and white is 1. If false, black is -1 and white is 1", true));
    auto blend = TerrainParameter("blend", OpParamType::String, "How heights are blended", std::string{"add"});
    blend.enumValues = {"add", "replace", "max", "min"};
    stamp.params.push_back(std::move(blend));
    stamp.exec = [heightHistory](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "There is no target terrain.");
        }
        math::Vector3 normal;
        if (!scene::TryTerrainNormalToWorld(go->transform, math::Vector3::UP, normal)) {
            return OpResult::Err("BAD_TERRAIN", "The terrain transform is invalid.");
        }
        const auto& terrain = *go->GetComponent<scene::TerrainComponent>();
        TerrainHeightStampSettings settings;
        settings.centerLocal = ToTerrainLocal(go->transform, args.GetVec3("center"));
        settings.width = args.GetFloat("width", 20.0f);
        settings.depth = args.GetFloat("depth", 20.0f);
        settings.rotationDegrees = args.GetFloat("rotation", 0.0f);
        settings.heightScale = args.GetFloat("heightScale", 10.0f);
        settings.heightOffset = args.GetFloat("heightOffset", 0.0f);
        settings.strength = args.GetFloat("strength", 1.0f);
        settings.edgeFade = args.GetFloat("edgeFade", 0.1f);
        const auto blendName = args.GetString("blend", "add");
        if (blendName == "replace") {
            settings.blend = TerrainHeightStampBlend::REPLACE;
        } else if (blendName == "max") {
            settings.blend = TerrainHeightStampBlend::MAXIMUM;
        } else if (blendName == "min") {
            settings.blend = TerrainHeightStampBlend::MINIMUM;
        }
        if (!IsValidTerrainHeightStamp(terrain, settings)) {
            return OpResult::Err("BAD_ARG", "The stamp size, height, strength, fade or center position is invalid.");
        }
        scene::TerrainComponent image;
        // 読み込みはクリック時だけ。貼り付けの格子密度へ再標本化し、毎フレームの画像I/Oを避ける。
        image.columns = static_cast<int>(std::clamp(std::ceil(static_cast<double>(settings.width) / terrain.cellSize) + 1.0, 2.0, 4097.0));
        image.rows = static_cast<int>(std::clamp(std::ceil(static_cast<double>(settings.depth) / terrain.cellSize) + 1.0, 2.0, 4097.0));
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, image, args.GetBool("unipolar", true))) {
            return OpResult::Err("IMPORT_FAILED", "Cannot load the height image. The terrain is unchanged.");
        }
        TerrainHeightEdit edit;
        if (!PlanTerrainHeightStamp(terrain, image, settings, edit)) {
            return OpResult::Err("BAD_TERRAIN", "The height data is invalid. The terrain is unchanged.");
        }
        return CommitTerrainHeightEdit(context, *go, std::move(edit), "Stamp Terrain Heightmap", *heightHistory);
    };
    registry.Register(std::move(stamp));

    auto biome = TerrainMutation("terrain.biome.bake", "Bake Grass Rock Snow");
    biome.desc = "Determines three layers (grass, rock, snow) from world elevation and slope. Fiber and scatter can reference the saved layers.";
    biome.caution = "Replaces the paint of all vertices. Turn off Auto Blend in the materials. Undoable.";
    biome.params.push_back(TerrainParameter("grassLayer", OpParamType::Int, "Existing layer index for grass", 0));
    biome.params.push_back(TerrainParameter("rockLayer", OpParamType::Int, "Existing layer index for rock", 1));
    biome.params.push_back(TerrainParameter("snowLayer", OpParamType::Int, "Existing layer index for snow", 2));
    biome.params.push_back(TerrainParameter("snowHeight", OpParamType::Float, "World Y of the snow line center [m]", 420.0f));
    biome.params.push_back(TerrainParameter("snowFade", OpParamType::Float, "Transition width of the snow line [m]. 0 is a hard threshold", 60.0f));
    biome.params.push_back(TerrainParameter("rockSlope", OpParamType::Float, "Slope center at which terrain turns to rock [degrees]", 38.0f));
    biome.params.push_back(TerrainParameter("slopeFade", OpParamType::Float, "Transition width of the slope [degrees]", 10.0f));
    biome.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "There is no target terrain.");
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        TerrainBiomeSettings settings;
        settings.grassLayer = args.GetInt("grassLayer", 0);
        settings.rockLayer = args.GetInt("rockLayer", 1);
        settings.snowLayer = args.GetInt("snowLayer", 2);
        settings.snowHeight = args.GetFloat("snowHeight", 420.0f);
        settings.snowFade = args.GetFloat("snowFade", 60.0f);
        settings.rockSlope = args.GetFloat("rockSlope", 38.0f);
        settings.slopeFade = args.GetFloat("slopeFade", 10.0f);
        if (!BakeTerrainBiome(after, go->transform, settings)) {
            return OpResult::Err("BAD_ARG", "Three distinct layers, finite elevation and slope values, and a valid terrain are required.");
        }
        return CommitTerrain(context, *go, std::move(after), "Bake Grass Rock Snow", false);
    };
    registry.Register(std::move(biome));

    auto mask = TerrainMutation("terrain.layer.import_mask", "Import Terrain Layer Mask");
    mask.desc = "Blends the white of a linear image into the target layer and keeps the existing distribution where it is black. Does not change the terrain height.";
    mask.params.push_back(TerrainParameter("path", OpParamType::String, "Mask image such as a PNG"));
    mask.params.push_back(TerrainParameter("layer", OpParamType::Int, "Existing target layer index"));
    mask.params.push_back(TerrainParameter("strength", OpParamType::Float, "Strength to apply [0,1]", 1.0f));
    mask.params.push_back(TerrainParameter("invert", OpParamType::Bool, "Invert black and white", false));
    mask.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "There is no target terrain.");
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        const int layer = args.GetInt("layer", -1);
        const float strength = args.GetFloat("strength", 1.0f);
        if (layer < 0 || layer >= after.LayerCount() || !std::isfinite(strength) || strength < 0.0f || strength > 1.0f
            || !IsValidTerrainDimension(after.columns) || !IsValidTerrainDimension(after.rows)) {
            return OpResult::Err("BAD_ARG", "The layer index, strength or terrain dimensions are invalid.");
        }
        scene::TerrainComponent image;
        image.columns = after.columns;
        image.rows = after.rows;
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, image, true)) {
            return OpResult::Err("IMPORT_FAILED", "Cannot load the mask image.");
        }
        after.EnsureSplat();
        for (size_t vertex = 0; vertex < image.heightData.size(); ++vertex) {
            const float coverage = args.GetBool("invert", false) ? 1.0f - image.heightData[vertex] : image.heightData[vertex];
            const auto offset = vertex * scene::TERRAIN_SPLAT_SLOTS;
            scene::terrain_splat::BlendToward(after.splatIndices.data() + offset, after.splatWeights.data() + offset, layer, coverage * strength);
        }
        return CommitTerrain(context, *go, std::move(after), "Import Terrain Layer Mask", false);
    };
    registry.Register(std::move(mask));
}

/// @brief terrain.resize を登録する。
void RegisterTerrainResizeOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id        = "terrain.resize";
    op.label     = "Resize Terrain";
    op.category  = "Terrain";
    op.desc      = "Changes the columns / rows of a Terrain. Existing data is kept where the sizes overlap,"
                   "and the extended area is initialized as flat layer 0. Goes through the same Resize() as the Inspector.";
    op.caution   = "Shrinking discards height / splat data outside the new range (can be restored with Undo).";
    op.kind      = OpKind::Mutation;
    op.undoLabel = "AI: Resize Terrain";

    OpParam nodeParam;
    nodeParam.name = "node";
    nodeParam.type = OpParamType::NodeId;
    nodeParam.desc = "GameObject that has the target Terrain. Defaults to the selected one";
    nodeParam.required = false;

    OpParam columnsParam;
    columnsParam.name = "columns";
    columnsParam.type = OpParamType::Int;
    columnsParam.desc = "Vertex count in the X direction (2-4097)";

    OpParam rowsParam;
    rowsParam.name = "rows";
    rowsParam.type = OpParamType::Int;
    rowsParam.desc = "Vertex count in the Z direction (2-4097)";

    op.params = { nodeParam, columnsParam, rowsParam };
    op.poll = [](const OpContext& context, const OpArgs& args) {
        scene::GameObject* go = ResolveTerrainNode(context, args.GetString("node"));
        if (go == nullptr || go->GetComponent<scene::TerrainComponent>() == nullptr) {
            return false;
        }
        return IsValidTerrainDimension(args.GetInt("columns"))
            && IsValidTerrainDimension(args.GetInt("rows"));
    };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* go = ResolveTerrainNode(context, args.GetString("node"));
        if (go == nullptr) {
            return OpResult::Err("NO_NODE", "Target GameObject not found.");
        }
        auto* terrain = go->GetComponent<scene::TerrainComponent>();
        if (terrain == nullptr) {
            return OpResult::Err("NOT_PRESENT", "TerrainComponent is not attached.");
        }

        const int columns = args.GetInt("columns");
        const int rows = args.GetInt("rows");
        if (!IsValidTerrainDimension(columns) || !IsValidTerrainDimension(rows)) {
            return OpResult::Err("BAD_ARG", "columns and rows must be in the range 2-4097.");
        }
        if (terrain->columns == columns && terrain->rows == rows) {
            OpResult result;
            result.noChange = true;
            result.message = "The Terrain size did not change.";
            return result;
        }

        scene::TerrainComponent after = *terrain;
        after.Resize(columns, rows);
        return CommitTerrain(context, *go, std::move(after), "Resize Terrain");
    };

    registry.Register(std::move(op));
}

} // namespace terrain_ops

} // namespace fbzz::editor
