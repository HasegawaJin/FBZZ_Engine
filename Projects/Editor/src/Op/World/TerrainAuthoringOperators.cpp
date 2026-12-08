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
    carve.desc = "既存 Spline River に沿って川床と川岸を成形します。";
    carve.params[0] = TerrainParameter("node", OpParamType::NodeId, "対象の川。省略時は選択中", std::string{});
    carve.params.push_back(TerrainParameter("terrain", OpParamType::NodeId, "掘削する Terrain の GUID"));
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
    AddRuleRange(carve, "bankWidth", "水面の外側に成形する幅[m]", carveDefaults.bankWidth, 0.0f, 512.0f);
    AddRuleRange(carve, "bankRise", "水面から肩までの高さ[m]", carveDefaults.bankRise, 0.0f, 100.0f);
    AddRuleRange(carve, "endFade", "両端の掘削を弱める長さ[m]", carveDefaults.endFade, 0.0f, 512.0f);
    AddRuleRange(carve, "maxCut", "掘削の最大切り下げ[m]", carveDefaults.maxCut, 0.01f, 1000.0f);
    carve.params.push_back(TerrainParameter("bankLayer", OpParamType::Int, "岸に塗る既存レイヤー。-1で無効", carveDefaults.bankLayer));
    carve.params.push_back(TerrainParameter("protectedLayer", OpParamType::Int,
        "掘削・塗り分けから守る道などの既存レイヤー。-1で無効", carveDefaults.protectedLayer));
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
    blendSeam.desc = "共有辺を保持して、選択地形の内側を隣の斜面になじませる。";
    blendSeam.params.push_back(TerrainParameter("neighbor", OpParamType::NodeId, "隣接する参照地形のGUID"));
    auto rows = TerrainParameter("blendRows", OpParamType::Int, "補正を広げる内側の行数", 6);
    rows.hasRange = true;
    rows.minValue = 1.0f;
    rows.maxValue = 64.0f;
    blendSeam.params.push_back(std::move(rows));
    AddRuleRange(blendSeam, "strength", "Blend strength", 1.0f, 0.0f, 1.0f);
    AddRuleRange(blendSeam, "maxCorrection", "Max height correction [m]", 8.0f, 0.0f, 1000.0f);
    blendSeam.exec = BlendTerrainSeam;
    registry.Register(std::move(blendSeam));

    auto ridge = TerrainMutation("terrain.relief.sculpt", "Sculpt Terrain Ridge or Valley");
    ridge.desc = "軸・曲がり・左右の裾幅を指定して尾根または谷を加える。端と裾は既存の地形へ滑らかにつなぐ。";
    ridge.params.push_back(TerrainParameter("start", OpParamType::Vec3, "起点のワールドXZ"));
    ridge.params.push_back(TerrainParameter("end", OpParamType::Vec3, "終点のワールドXZ"));
    const TerrainRidgeSettings defaults;
    AddRuleRange(ridge, "height", "高さの増分[m]。負は谷", defaults.height, -10000.0f, 10000.0f);
    AddRuleRange(ridge, "leftWidth", "左側の裾幅[m]", defaults.leftWidth, 0.25f, 10000.0f);
    AddRuleRange(ridge, "rightWidth", "右側の裾幅[m]", defaults.rightWidth, 0.25f, 10000.0f);
    AddRuleRange(ridge, "bend", "中央の左向きの曲がり[m]", defaults.bend, -10000.0f, 10000.0f);
    AddRuleRange(ridge, "peakAlong", "軸に沿ったピーク位置[0.1,0.9]", defaults.peakAlong, 0.1f, 0.9f);
    ridge.exec = [defaults, heightHistory](OpContext& context, const OpArgs& args) {
        auto* owner = ResolveTerrainNode(context, args.GetString("node"));
        auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || !terrain->enabled || !owner->activeInHierarchy() || context.ctx.IsLocked(owner->GetID())) {
            return OpResult::Err("NO_TERRAIN", "編集可能な有効 Terrain を指定してください。");
        }
        scene::FlushWorldTransforms(*context.ctx.activeScene);
        const TerrainRidgeSettings settings{args.GetVec3("start"), args.GetVec3("end"),
            args.GetFloat("height", defaults.height), args.GetFloat("leftWidth", defaults.leftWidth),
            args.GetFloat("rightWidth", defaults.rightWidth), args.GetFloat("bend", defaults.bend),
            args.GetFloat("peakAlong", defaults.peakAlong)};
        TerrainHeightEdit edit;
        if (!PlanTerrainRidge(*terrain, owner->transform, settings, edit)) {
            return OpResult::Err("BAD_RELIEF", "尾根の寸法・地形の変換・編集予算を確認してください。");
        }
        return CommitTerrainHeightEdit(context, *owner, std::move(edit), "Sculpt Terrain Ridge or Valley", *heightHistory);
    };
    registry.Register(std::move(ridge));

    auto massif = TerrainMutation("terrain.relief.massif", "Sculpt Mountain Ridges and Valleys");
    massif.desc = "主尾根から左右に支尾根を伸ばし、その間の谷を成形します。";
    massif.params.push_back(TerrainParameter("start", OpParamType::Vec3, "主尾根の起点のワールドXZ"));
    massif.params.push_back(TerrainParameter("end", OpParamType::Vec3, "主尾根の終点のワールドXZ"));
    massif.params.push_back(TerrainParameter("branchesPerSide", OpParamType::Int, "各斜面の支尾根数。2〜4", 3));
    massif.params.push_back(TerrainParameter("seed", OpParamType::Int, "支尾根と侵食の非負シード", 1));
    AddRuleRange(massif, "height", "主尾根の増分[m]", 65.0f, 0.1f, 10000.0f);
    AddRuleRange(massif, "leftWidth", "左斜面の広がり[m]", 95.0f, 4.0f, 4000.0f);
    AddRuleRange(massif, "rightWidth", "右斜面の広がり[m]", 60.0f, 4.0f, 4000.0f);
    AddRuleRange(massif, "bend", "主尾根の中央の曲がり[m]", 0.0f, -4000.0f, 4000.0f);
    AddRuleRange(massif, "erosion", "谷筋の水食の強さ。0で無効", 0.35f, 0.0f, 1.0f);
    massif.exec = [](OpContext& context, const OpArgs& args) {
        auto* owner = ResolveTerrainNode(context, args.GetString("node"));
        const auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || !terrain->enabled || !owner->activeInHierarchy() || context.ctx.IsLocked(owner->GetID())) {
            return OpResult::Err("NO_TERRAIN", "編集可能な Terrain を指定してください。");
        }
        const int seed = args.GetInt("seed", 1);
        if (seed < 0) {
            return OpResult::Err("BAD_SEED", "非負のシードを指定してください。");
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
            return OpResult::Err("BAD_MASSIF", "主尾根の長さ、裾幅、地形の変換と編集範囲を確認してください。");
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
    alpine.desc = "同梱HeightMapを513角・格子4m・高さ640mで読み、草地・岩肌・雪を設定する。";
    alpine.caution = "対象地形の高さ・寸法・材質レイヤー・塗りを置換します。穴は重なる範囲で保持、Undo可能。";
    alpine.params.push_back(TerrainParameter("path", OpParamType::String, "空は同梱AlpineRange。別のHeightMapへ差し替え可能", std::string{}));
    alpine.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "対象地形がありません");
        }
        const char* materialPaths[] = {"Assets/Terrain/Alpine/Grass.mat", "Assets/Terrain/Alpine/Rock.mat", "Assets/Terrain/Alpine/Snow.mat"};
        for (const char* material : materialPaths) {
            std::error_code error;
            if (!std::filesystem::is_regular_file(std::filesystem::u8path(ResolveTerrainInput(context.ctx, material)), error)) {
                return OpResult::Err("MISSING_ASSETS", "Alpine素材を含むSDKを公開するか、Assets/Terrain/Alpineをプロジェクトへコピーしてください");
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
            return OpResult::Err("IMPORT_FAILED", "Alpine HeightMapを読み込めません。地形は未変更です");
        }
        after.layerMaterials = {
            "guid:c1e517a39c8257bd81be5f88fdef2de8|Assets/Terrain/Alpine/Grass.mat",
            "guid:aaa2d58a9d655d1cb84ff5afcc0ff855|Assets/Terrain/Alpine/Rock.mat",
            "guid:cddccaae2812585a831e6439a2a0d14f|Assets/Terrain/Alpine/Snow.mat"};
        TerrainBiomeSettings settings;
        settings.snowHeight += go->transform.worldPosition.y;
        if (!BakeTerrainBiome(after, go->transform, settings)) {
            return OpResult::Err("BAD_TERRAIN", "地形の変換または高さが不正です");
        }
        after.RequestMaterialRebuild();
        return CommitTerrain(context, *go, std::move(after), "Alpine Starter");
    };
    registry.Register(std::move(alpine));

    auto import = TerrainMutation("terrain.heightmap.import", "Import Terrain Heightmap");
    import.desc = "線形の高さ画像を取り込む。任意の寸法設定と画像を同じ Undo で確定する。";
    import.params.push_back(TerrainParameter("path", OpParamType::String, "PNG / TGA / DDS のパスまたは GUID"));
    import.params.push_back(TerrainParameter("unipolar", OpParamType::Bool, "黒を高さ0にする。falseは灰を0にする", true));
    import.params.push_back(TerrainParameter("columns", OpParamType::Int, "X頂点数2〜4097。0は維持", 0));
    import.params.push_back(TerrainParameter("rows", OpParamType::Int, "Z頂点数2〜4097。0は維持", 0));
    import.params.push_back(TerrainParameter("cellSize", OpParamType::Float, "格子間隔[m]。0は維持", 0.0f));
    import.params.push_back(TerrainParameter("maxHeight", OpParamType::Float, "白の高さ[m]。0は維持", 0.0f));
    import.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "対象地形がありません");
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        const int columns = args.GetInt("columns", 0);
        const int rows = args.GetInt("rows", 0);
        const float cellSize = args.GetFloat("cellSize", 0.0f);
        const float maxHeight = args.GetFloat("maxHeight", 0.0f);
        // 0 は既存値を維持する指定。変更する寸法と尺度だけを範囲内に制限する。
        constexpr char INVALID_IMPORT_SIZE[] = "寸法・格子間隔・高さの範囲が不正です";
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
            return OpResult::Err("BAD_ARG", "地形の頂点数は2〜4097で指定してください");
        }
        if (cellSize) {
            after.cellSize = cellSize;
        }
        if (maxHeight) {
            after.maxHeight = maxHeight;
        }
        if (!std::isfinite(after.cellSize) || after.cellSize <= 0.0f || !std::isfinite(after.maxHeight) || after.maxHeight <= 0.0f) {
            return OpResult::Err("BAD_ARG", "地形の格子間隔と高さは正の有限値が必要です");
        }
        if (after.columns != nextColumns || after.rows != nextRows) {
            after.Resize(nextColumns, nextRows);
        }
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, after, args.GetBool("unipolar", true))) {
            return OpResult::Err("IMPORT_FAILED", "高さ画像を読み込めません。地形は変更していません");
        }
        return CommitTerrain(context, *go, std::move(after), "Import Terrain Heightmap");
    };
    registry.Register(std::move(import));

    auto stamp = TerrainMutation("terrain.heightmap.stamp", "Stamp Terrain Heightmap");
    stamp.desc = "高さ画像を対象地形の矩形範囲へ一回貼り付ける。範囲外の高さ・材質・穴は保持する。";
    stamp.params.push_back(TerrainParameter("path", OpParamType::String, "PNG / TGA / DDS のパスまたは GUID"));
    stamp.params.push_back(TerrainParameter("center", OpParamType::Vec3, "貼り付け中心のworld座標[m]"));
    stamp.params.push_back(TerrainParameter("width", OpParamType::Float, "地形ローカルX幅[m]、0より大きく100000以下", 20.0f));
    stamp.params.push_back(TerrainParameter("depth", OpParamType::Float, "地形ローカルZ幅[m]、0より大きく100000以下", 20.0f));
    stamp.params.push_back(TerrainParameter("rotation", OpParamType::Float, "地形ローカル+Y軸回転[度]", 0.0f));
    stamp.params.push_back(TerrainParameter("heightScale", OpParamType::Float, "画像値に掛ける地形ローカル高さ[m]、負で上下反転", 10.0f));
    stamp.params.push_back(TerrainParameter("heightOffset", OpParamType::Float, "地形ローカル基準高[m]。addでは加算量", 0.0f));
    stamp.params.push_back(TerrainParameter("strength", OpParamType::Float, "一回の合成強度[0,1]、時間非依存", 1.0f));
    stamp.params.push_back(TerrainParameter("edgeFade", OpParamType::Float, "各辺から内側へぼかすUV幅[0,0.5]", 0.1f));
    stamp.params.push_back(TerrainParameter("unipolar", OpParamType::Bool, "黒0・白1。falseは黒-1・白1", true));
    auto blend = TerrainParameter("blend", OpParamType::String, "高さの合成方式", std::string{"add"});
    blend.enumValues = {"add", "replace", "max", "min"};
    stamp.params.push_back(std::move(blend));
    stamp.exec = [heightHistory](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "対象地形がありません");
        }
        math::Vector3 normal;
        if (!scene::TryTerrainNormalToWorld(go->transform, math::Vector3::UP, normal)) {
            return OpResult::Err("BAD_TERRAIN", "地形の変換が不正です");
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
            return OpResult::Err("BAD_ARG", "貼り付け寸法・高さ・強度・ぼかし・中心座標が不正です");
        }
        scene::TerrainComponent image;
        // 読み込みはクリック時だけ。貼り付けの格子密度へ再標本化し、毎フレームの画像I/Oを避ける。
        image.columns = static_cast<int>(std::clamp(std::ceil(static_cast<double>(settings.width) / terrain.cellSize) + 1.0, 2.0, 4097.0));
        image.rows = static_cast<int>(std::clamp(std::ceil(static_cast<double>(settings.depth) / terrain.cellSize) + 1.0, 2.0, 4097.0));
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, image, args.GetBool("unipolar", true))) {
            return OpResult::Err("IMPORT_FAILED", "高さ画像を読み込めません。地形は未変更です");
        }
        TerrainHeightEdit edit;
        if (!PlanTerrainHeightStamp(terrain, image, settings, edit)) {
            return OpResult::Err("BAD_TERRAIN", "高さデータが不正です。地形は未変更です");
        }
        return CommitTerrainHeightEdit(context, *go, std::move(edit), "Stamp Terrain Heightmap", *heightHistory);
    };
    registry.Register(std::move(stamp));

    auto biome = TerrainMutation("terrain.biome.bake", "Bake Grass Rock Snow");
    biome.desc = "world標高・傾斜から草地・岩肌・雪の3層を確定する。Fiberと配置は保存層を参照できる。";
    biome.caution = "全頂点の塗りを置換します。材質の Auto Blend はオフにしてください。Undo可能。";
    biome.params.push_back(TerrainParameter("grassLayer", OpParamType::Int, "草地の既存層番号", 0));
    biome.params.push_back(TerrainParameter("rockLayer", OpParamType::Int, "岩の既存層番号", 1));
    biome.params.push_back(TerrainParameter("snowLayer", OpParamType::Int, "雪の既存層番号", 2));
    biome.params.push_back(TerrainParameter("snowHeight", OpParamType::Float, "雪線の中心world Y[m]", 420.0f));
    biome.params.push_back(TerrainParameter("snowFade", OpParamType::Float, "雪線の遷移幅[m]。0は段階判定", 60.0f));
    biome.params.push_back(TerrainParameter("rockSlope", OpParamType::Float, "岩に変わる傾斜の中心[度]", 38.0f));
    biome.params.push_back(TerrainParameter("slopeFade", OpParamType::Float, "傾斜の遷移幅[度]", 10.0f));
    biome.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "対象地形がありません");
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
            return OpResult::Err("BAD_ARG", "異なる3層と有限の標高・傾斜、正常な地形が必要です");
        }
        return CommitTerrain(context, *go, std::move(after), "Bake Grass Rock Snow", false);
    };
    registry.Register(std::move(biome));

    auto mask = TerrainMutation("terrain.layer.import_mask", "Import Terrain Layer Mask");
    mask.desc = "線形画像の白を対象層へ混ぜ、黒は既存分布を保つ。地形の高さは変えない。";
    mask.params.push_back(TerrainParameter("path", OpParamType::String, "PNG等のマスク画像"));
    mask.params.push_back(TerrainParameter("layer", OpParamType::Int, "対象の既存層番号"));
    mask.params.push_back(TerrainParameter("strength", OpParamType::Float, "適用強度[0,1]", 1.0f));
    mask.params.push_back(TerrainParameter("invert", OpParamType::Bool, "白黒を反転", false));
    mask.exec = [](OpContext& context, const OpArgs& args) {
        auto* go = ResolveTerrainNode(context, args.GetString("node"));
        if (!go || !go->GetComponent<scene::TerrainComponent>()) {
            return OpResult::Err("NO_TERRAIN", "対象地形がありません");
        }
        auto after = *go->GetComponent<scene::TerrainComponent>();
        const int layer = args.GetInt("layer", -1);
        const float strength = args.GetFloat("strength", 1.0f);
        if (layer < 0 || layer >= after.LayerCount() || !std::isfinite(strength) || strength < 0.0f || strength > 1.0f
            || !IsValidTerrainDimension(after.columns) || !IsValidTerrainDimension(after.rows)) {
            return OpResult::Err("BAD_ARG", "層番号・強度・地形寸法が不正です");
        }
        scene::TerrainComponent image;
        image.columns = after.columns;
        image.rows = after.rows;
        const auto path = ResolveTerrainInput(context.ctx, args.GetString("path"));
        if (path.empty() || !scene::LoadHeightMapFromFile(path, image, true)) {
            return OpResult::Err("IMPORT_FAILED", "マスク画像を読み込めません");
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
    op.desc      = "Terrain の columns / rows を変更する。既存データは重なる範囲を保持し、"
                   "拡張領域は平坦な layer 0 として初期化する。Inspector と同じ Resize() を通る。";
    op.caution   = "縮小すると範囲外の height / splat データは破棄される (Undo で復元できる)。";
    op.kind      = OpKind::Mutation;
    op.undoLabel = "AI: Resize Terrain";

    OpParam nodeParam;
    nodeParam.name = "node";
    nodeParam.type = OpParamType::NodeId;
    nodeParam.desc = "対象 Terrain を持つ GameObject。省略時は選択中のもの";
    nodeParam.required = false;

    OpParam columnsParam;
    columnsParam.name = "columns";
    columnsParam.type = OpParamType::Int;
    columnsParam.desc = "X 方向の頂点数 (2〜4097)";

    OpParam rowsParam;
    rowsParam.name = "rows";
    rowsParam.type = OpParamType::Int;
    rowsParam.desc = "Z 方向の頂点数 (2〜4097)";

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
            return OpResult::Err("NO_NODE", "対象の GameObject が見つかりません");
        }
        auto* terrain = go->GetComponent<scene::TerrainComponent>();
        if (terrain == nullptr) {
            return OpResult::Err("NOT_PRESENT", "TerrainComponent が装着されていません");
        }

        const int columns = args.GetInt("columns");
        const int rows = args.GetInt("rows");
        if (!IsValidTerrainDimension(columns) || !IsValidTerrainDimension(rows)) {
            return OpResult::Err("BAD_ARG", "columns と rows は 2〜4097 で指定してください");
        }
        if (terrain->columns == columns && terrain->rows == rows) {
            OpResult result;
            result.noChange = true;
            result.message = "Terrain のサイズは変わりませんでした";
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
