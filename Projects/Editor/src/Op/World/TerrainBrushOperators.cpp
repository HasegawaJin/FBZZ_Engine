/// @file    TerrainBrushOperators.cpp
/// @brief   地形のブラシ編集 (sculpt / paint / ramp / hole) とレイヤーへのマテリアル割り当ての Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの terrain.sculpt / terrain.paint / terrain.ramp / terrain.hole / terrain.setLayerMaterial の編集の実体は、この Operator が持つ。バスは payload を引数へ写して呼ぶだけ。
/// @note マウスドラッグを持たない呼び出し元 (AI) のため、ストローク 1 回分を 1 コマンドとして受ける。5 つとも適用前の command を返す (deferredApply)。適用・dryRun・transaction は呼び出し側が行う。
/// @note 引数は未指定を許し、検証と文言は exec で行う (宣言の必須・範囲検査に任せると、AI バスの応答 (エラーコード・文言) が変わるため)。
/// @see Docs/design/terrain-layers.md
#include "TerrainBrushOperatorsInternal.hpp"

#include "Op/Asset/ProjectFileResolve.hpp"
#include "Op/OperatorSupport.hpp"
#include "Tools/TerrainBrush.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor {

std::vector<TerrainHit> CollectTerrainsUnderBrush(scene::Scene& activeScene, const math::Vector3& worldCenter,
                                                  float radius, const std::string& restrictToNodeId)
{
    std::vector<TerrainHit> hits;
    for (scene::EntityID eid : activeScene.GetEntities<scene::TerrainComponent>()) {
        scene::GameObject* go = activeScene.GetGameObject(eid);
        auto* terrain = activeScene.GetComponent<scene::TerrainComponent>(eid);
        if (go == nullptr || terrain == nullptr || !terrain->enabled) {
            continue;
        }
        if (!restrictToNodeId.empty() && go->instanceId != restrictToNodeId) {
            continue;
        }
        const math::Vector3 local = ToTerrainLocal(go->transform, worldCenter);
        // 半径 0 の問い合わせ (sample) でも矩形内なら拾えるよう、下限を 0 として扱う。
        if (!BrushOverlapsTerrainXZ(*terrain, local, std::max(radius, 0.0f))) {
            continue;
        }
        hits.push_back({ go, terrain, local });
    }
    return hits;
}

namespace {

/// @brief 範囲を持つ数値引数 (seed) を double で読む。Int でも Float でも受ける。
bool ReadSeedNumber(const OpArgs& args, const char* name, double& out)
{
    const OpData* data = args.GetData(name);
    if (data == nullptr || (!data->IsInt() && !data->IsFloat())) {
        return false;
    }
    out = data->IsInt() ? static_cast<double>(data->AsInt64()) : data->AsDouble();
    return true;
}

/// @brief 数値引数があれば out へ読む。
bool ReadNumber(const OpArgs& args, const char* name, double& out)
{
    if (!args.Has(name)) {
        return false;
    }
    out = static_cast<double>(args.GetFloat(name));
    return true;
}

/// @brief ブラシ形状 (radius / strength / falloff) を引数から読む。sculpt / paint / ramp で共用する。
bool ReadTerrainBrush(const OpArgs& args, TerrainBrush& outBrush, std::string& outError)
{
    if (args.Has("radius")) {
        outBrush.radius = args.GetFloat("radius");
    }
    if (args.Has("strength")) {
        outBrush.strength = args.GetFloat("strength");
    }
    const std::string falloff = util::StringUtils::ToLowerCopy(args.GetString("falloff"));
    if (!falloff.empty()) {
        if (falloff == "linear") {
            outBrush.falloff = TerrainFalloff::Linear;
        } else if (falloff == "smooth") {
            outBrush.falloff = TerrainFalloff::Smooth;
        } else if (falloff == "gaussian") {
            outBrush.falloff = TerrainFalloff::Gaussian;
        } else {
            outError = "falloff must be linear / smooth / gaussian.";
            return false;
        }
    }
    if (!(outBrush.radius > 0.0f) || outBrush.radius > 500.0f) {
        outError = "radius must be greater than 0 and at most 500.";
        return false;
    }
    if (!(outBrush.strength > 0.0f) || outBrush.strength > 1.0f) {
        outError = "strength must be greater than 0 and at most 1.";
        return false;
    }
    return true;
}

/// @brief sculpt の op 固有パラメーター (ノイズ・侵食・段々) を読む。未指定は TerrainBrush の既定値のまま。
/// @see https://history.siggraph.org/learning/the-synthesis-and-rendering-of-eroded-fractal-terrains-by-musgrave-kolb-and-mace/
/// @see https://www.firespark.de/resources/downloads/implementation%20of%20a%20methode%20for%20hydraulic%20erosion.pdf
bool ReadTerrainSculptParams(const OpArgs& args, TerrainBrush& outBrush, std::string& outError)
{
    double value = 0.0;
    if (ReadNumber(args, "noiseScale", value)) {
        if (!(value > 0.0) || value > 1000.0) {
            outError = "noiseScale must be greater than 0 and at most 1000 [m].";
            return false;
        }
        outBrush.noiseScale = static_cast<float>(value);
    }
    if (ReadNumber(args, "noiseOctaves", value)) {
        if (value < 1.0 || value > 8.0) {
            outError = "noiseOctaves must be in the range 1-8.";
            return false;
        }
        outBrush.noiseOctaves = static_cast<int>(value);
    }
    if (ReadSeedNumber(args, "seed", value)) {
        if (value < 0.0 || value > 4294967295.0) {
            outError = "seed must be an integer in the range 0-4294967295.";
            return false;
        }
        outBrush.seed = static_cast<std::uint32_t>(value);
    }
    if (ReadNumber(args, "terraceStep", value)) {
        if (!(value > 0.0) || value > 1000.0) {
            outError = "terraceStep must be greater than 0 and at most 1000 [m].";
            return false;
        }
        outBrush.terraceStep = static_cast<float>(value);
    }
    if (ReadNumber(args, "terraceSharpness", value)) {
        if (value < 0.0 || value > 1.0) {
            outError = "terraceSharpness must be in the range 0-1.";
            return false;
        }
        outBrush.terraceSharpness = static_cast<float>(value);
    }
    if (ReadNumber(args, "talus", value)) {
        if (!(value > 0.0) || !(value < 90.0)) {
            outError = "talus must be greater than 0 and less than 90 [degrees].";
            return false;
        }
        outBrush.talusDegrees = static_cast<float>(value);
    }
    if (ReadNumber(args, "droplets", value)) {
        if (value < 1.0 || value > 4096.0) {
            outError = "droplets must be in the range 1-4096.";
            return false;
        }
        outBrush.erosionDroplets = static_cast<int>(value);
    }
    return true;
}

/// @brief Terrain の Undo 単位。触れた Terrain を丸ごとスナップショットして戻す (TerrainTool と同じ方式)。
/// @note 高さ・スプラット・穴は差分記述が複雑なため、部分復元でなくストローク単位のコピーで揃える。
struct TerrainSnapshot {
    std::string             instanceId; ///< 地形オブジェクトの GUID。
    scene::TerrainComponent component; ///< スナップショットした地形コンポーネント。
};

std::unique_ptr<ICommand> MakeTerrainEditCommand(scene::Scene* activeScene, const std::string& label,
                                                 std::vector<TerrainSnapshot> before, std::vector<TerrainSnapshot> after,
                                                 std::function<void()> markDirty)
{
    auto apply = [activeScene, markDirty](const std::vector<TerrainSnapshot>& values) {
        for (const TerrainSnapshot& snapshot : values) {
            scene::GameObject* target = activeScene->FindByGuid(snapshot.instanceId);
            if (target == nullptr) {
                continue;
            }
            auto* component = target->GetComponent<scene::TerrainComponent>();
            if (component == nullptr) {
                continue;
            }
            *component = snapshot.component;
            component->heightDirty = true;
            component->splatDirty = true;
            component->materialParamDirty = true;
            component->colliderDirty = true;
        }
        if (markDirty) {
            markDirty();
        }
    };
    auto beforeShared = std::make_shared<std::vector<TerrainSnapshot>>(std::move(before));
    auto afterShared  = std::make_shared<std::vector<TerrainSnapshot>>(std::move(after));
    return std::make_unique<LambdaCommand>(label, [apply, afterShared]() { apply(*afterShared); }, [apply, beforeShared]() { apply(*beforeShared); });
}

/// @brief Terrain が 1 枚も重ならないときのエラー。
OpResult NoTerrainError(const std::string& restrictTo, const char* whereText, const char* restrictedText)
{
    return OpResult::Err("NO_TERRAIN", restrictTo.empty()
        ? std::string(whereText)
        : std::string(restrictedText) + restrictTo);
}

/// @brief 5 つの Operator に共通の宣言 (種別・Undo 名・deferredApply) を組み立てる。
EditorOperator MakeTerrainBrushOperator(const char* id, const char* label, const char* desc, const char* undoLabel)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = "Terrain";
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    return op;
}

OpParam NodeFilterParameter()
{
    return MakeParam("node", OpParamType::String, "Targets only the Terrain with this instanceId. If omitted, all Terrains overlapping the brush range.");
}

/// @brief sculpt と paint の共通の流れ。op 固有の部分だけ isSculpt で分ける。
OpResult ExecBrushStroke(OpContext& context, const OpArgs& args, bool isSculpt)
{
    scene::Scene* scene = context.ctx.activeScene;
    if (scene == nullptr) {
        return OpResult::Err("NO_SCENE", "There is no active scene.");
    }
    if (!args.Has("position")) {
        return OpResult::Err("BAD_ARG", "position ([x,y,z] world coordinates) is required.");
    }
    const math::Vector3 center = args.GetVec3("position");
    TerrainBrush brush;
    std::string brushError;
    if (!ReadTerrainBrush(args, brush, brushError)) {
        return OpResult::Err("BAD_ARG", brushError);
    }
    int iterations = 1;
    if (args.Has("iterations")) {
        iterations = std::clamp(args.GetInt("iterations"), 1, 64);
    }

    const std::string restrictTo = args.GetString("node");
    std::vector<TerrainHit> hits = CollectTerrainsUnderBrush(*scene, center, brush.radius, restrictTo);
    if (hits.empty()) {
        return NoTerrainError(restrictTo, "No TerrainComponent overlaps that position.",
                              "The Terrain of the specified node does not overlap the brush range: ");
    }

    TerrainSculptOp sculptOp = TerrainSculptOp::Raise;
    float flattenTarget = 0.0f;
    int paintLayer = 0;
    if (isSculpt) {
        const std::string op = util::StringUtils::ToLowerCopy(args.GetString("operation"));
        if (op.empty() || op == "raise") {
            sculptOp = TerrainSculptOp::Raise;
        } else if (op == "lower") {
            sculptOp = TerrainSculptOp::Lower;
        } else if (op == "smooth") {
            sculptOp = TerrainSculptOp::Smooth;
        } else if (op == "flatten") {
            sculptOp = TerrainSculptOp::Flatten;
        } else if (op == "stamp") {
            sculptOp = TerrainSculptOp::Stamp;
        } else if (op == "noise") {
            sculptOp = TerrainSculptOp::Noise;
        } else if (op == "thermalerosion") {
            sculptOp = TerrainSculptOp::ThermalErosion;
        } else if (op == "hydraulicerosion") {
            sculptOp = TerrainSculptOp::HydraulicErosion;
        } else if (op == "terrace") {
            sculptOp = TerrainSculptOp::Terrace;
        } else {
            return OpResult::Err("BAD_ARG",
                "op must be raise/lower/smooth/flatten/stamp/noise/thermalErosion/hydraulicErosion/terrace.");
        }
        std::string paramError;
        if (!ReadTerrainSculptParams(args, brush, paramError)) {
            return OpResult::Err("BAD_ARG", paramError);
        }
        if (sculptOp == TerrainSculptOp::Flatten) {
            // 対話ツールは最初にクリックした高さを基準にする。AI にはクリックが無いため、明示指定が無ければブラシ中心の現在高さを基準にする (同じ意味論)。
            if (args.Has("targetHeight")) {
                flattenTarget = args.GetFloat("targetHeight");
            } else {
                const TerrainHit& primary = hits.front();
                flattenTarget = primary.terrain->GetHeightAt(primary.local.x, primary.local.z);
            }
        }
    } else {
        // 層数は Terrain ごとに可変。番号の範囲は基準になる先頭の Terrain で決める。
        const int layerCount = hits.front().terrain->LayerCount();
        if (layerCount <= 0) {
            return OpResult::Err("NO_LAYER", "The Terrain has no layers. Add layer=0 with terrain_set_layer_material.");
        }
        const std::string layerRange = "0-" + std::to_string(layerCount - 1);
        if (!args.Has("layer")) {
            return OpResult::Err("BAD_ARG", "layer (" + layerRange + ") is required");
        }
        paintLayer = args.GetInt("layer");
        if (paintLayer < 0 || paintLayer >= layerCount) {
            return OpResult::Err("BAD_ARG", "layer must be in the range " + layerRange + " (Terrain " + hits.front().go->instanceId
                + " layer count: " + std::to_string(layerCount) + ")");
        }
    }

    // Paint は Terrain ごとに塗る層を解決する。隣接 Terrain は layerMaterials の並びが異なり得るため、同じ index を塗ると別マテリアルへ塗ってしまう (TerrainTool と同じ規則)。
    const std::string sourceMaterial = isSculpt ? std::string{}
        : hits.front().terrain->layerMaterials[static_cast<size_t>(paintLayer)];

    // before/after を先に作り、コマンドはスナップショットの入れ替えだけを行う。
    std::vector<TerrainSnapshot> before;
    std::vector<TerrainSnapshot> after;
    std::vector<std::string> touched;
    before.reserve(hits.size());
    after.reserve(hits.size());
    for (const TerrainHit& hit : hits) {
        int layerForThisTerrain = paintLayer;
        if (!isSculpt && hit.terrain != hits.front().terrain) {
            layerForThisTerrain = ResolvePaintLayerForTerrain(*hit.terrain, sourceMaterial, paintLayer);
            // 対応する層が無い Terrain には塗らない。
            if (layerForThisTerrain < 0) {
                continue;
            }
        }
        before.push_back({ hit.go->instanceId, *hit.terrain });
        scene::TerrainComponent edited = *hit.terrain;
        // 反復番号を strokeStep に渡す。侵食の乱数が人の長押しと同じ列になる。
        for (int i = 0; i < iterations; ++i) {
            if (isSculpt) {
                ApplyTerrainSculpt(edited, hit.local, brush, sculptOp, flattenTarget, 1.0f, static_cast<std::uint32_t>(i));
            } else {
                ApplyTerrainPaint(edited, hit.local, brush, layerForThisTerrain, 1.0f);
            }
        }
        after.push_back({ hit.go->instanceId, std::move(edited) });
        touched.push_back(hit.go->instanceId);
    }
    if (touched.empty()) {
        return OpResult::Err("NO_TERRAIN", "No Terrain has the layer to paint.");
    }

    OpData detail = OpData::MakeObject();
    OpData terrainIds = OpData::MakeArray();
    for (const std::string& touchedId : touched) {
        terrainIds.Push(OpData(touchedId));
    }
    detail.Set("terrains", std::move(terrainIds));
    detail.Set("iterations", OpData(iterations));
    if (isSculpt && sculptOp == TerrainSculptOp::Flatten) {
        detail.Set("targetHeight", OpData(flattenTarget));
    }
    return DeferredResult(MakeTerrainEditCommand(scene,
                              HistoryLabel(context, isSculpt ? "Sculpt Terrain" : "Paint Terrain"),
                              std::move(before), std::move(after), context.ctx.markSceneDirty),
                          std::move(detail));
}

void RegisterSculptOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeTerrainBrushOperator("terrain.sculpt", "Sculpt Terrain",
        "Sculpts the terrain height with one brush stroke. op is raise / lower / smooth / flatten / stamp / noise / thermalErosion / hydraulicErosion / terrace.",
        "Sculpt Terrain");
    op.params = {
        NodeFilterParameter(),
        MakeParam("position", OpParamType::Vec3, "Brush center [x,y,z] (world coordinates)"),
        MakeParam("radius", OpParamType::Float, "Brush radius (greater than 0 and at most 500)"),
        MakeParam("strength", OpParamType::Float, "Strength (greater than 0 and at most 1)"),
        MakeParam("falloff", OpParamType::String, "Falloff: linear / smooth / gaussian"),
        MakeParam("iterations", OpParamType::Int, "Equivalent number of times the brush is held down (1-64)"),
        MakeParam("operation", OpParamType::String, "How to sculpt. Defaults to raise if omitted"),
        MakeParam("targetHeight", OpParamType::Float, "Base height for flatten. If omitted, the current height at the brush center"),
        MakeParam("noiseScale", OpParamType::Float, "Coarsest period of the noise [m]"),
        MakeParam("noiseOctaves", OpParamType::Float, "Number of noise octaves (1-8)"),
        MakeParam("seed", OpParamType::Data, "Random seed for noise / hydraulicErosion (0-4294967295)"),
        MakeParam("terraceStep", OpParamType::Float, "Step height of terrace [m]"),
        MakeParam("terraceSharpness", OpParamType::Float, "Step sharpness of terrace (0-1)"),
        MakeParam("talus", OpParamType::Float, "Angle of repose for thermalErosion [degrees]"),
        MakeParam("droplets", OpParamType::Float, "Number of water droplets for hydraulicErosion (1-4096)"),
    };
    op.exec = [](OpContext& context, const OpArgs& args) { return ExecBrushStroke(context, args, true); };
    registry.Register(std::move(op));
}

void RegisterPaintOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeTerrainBrushOperator("terrain.paint", "Paint Terrain",
        "Paints a terrain layer with one brush stroke. The layer to paint is resolved to the layer with the same material on each Terrain.",
        "Paint Terrain");
    op.params = {
        NodeFilterParameter(),
        MakeParam("position", OpParamType::Vec3, "Brush center [x,y,z] (world coordinates)"),
        MakeParam("radius", OpParamType::Float, "Brush radius (greater than 0 and at most 500)"),
        MakeParam("strength", OpParamType::Float, "Strength (greater than 0 and at most 1)"),
        MakeParam("falloff", OpParamType::String, "Falloff: linear / smooth / gaussian"),
        MakeParam("iterations", OpParamType::Int, "Equivalent number of times the brush is held down (1-64)"),
        MakeParam("layer", OpParamType::Int, "Index of the layer to paint"),
    };
    op.exec = [](OpContext& context, const OpArgs& args) { return ExecBrushStroke(context, args, false); };
    registry.Register(std::move(op));
}

/// 人の Ramp ツールは «押した点から離した点まで» の 1 ストロークで 1 回だけ当てる。AI も両端を渡して 1 回で済ませる。
void RegisterRampOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeTerrainBrushOperator("terrain.ramp", "Ramp Terrain",
        "Creates a ramp that slopes linearly from the start to the end in one stroke.", "Ramp Terrain");
    op.params = {
        NodeFilterParameter(),
        MakeParam("start", OpParamType::Vec3, "Ramp start [x,y,z] (world coordinates)"),
        MakeParam("end", OpParamType::Vec3, "Ramp end [x,y,z] (world coordinates)"),
        MakeParam("radius", OpParamType::Float, "Half the ramp width (greater than 0 and at most 500)"),
        MakeParam("strength", OpParamType::Float, "Strength (greater than 0 and at most 1)"),
        MakeParam("falloff", OpParamType::String, "Falloff: linear / smooth / gaussian"),
    };
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::Scene* scene = context.ctx.activeScene;
        if (scene == nullptr) {
            return OpResult::Err("NO_SCENE", "There is no active scene.");
        }
        if (!args.Has("start") || !args.Has("end")) {
            return OpResult::Err("BAD_ARG", "start and end ([x,y,z] world coordinates) are required.");
        }
        const math::Vector3 start = args.GetVec3("start");
        const math::Vector3 end = args.GetVec3("end");
        TerrainBrush brush;
        std::string brushError;
        if (!ReadTerrainBrush(args, brush, brushError)) {
            return OpResult::Err("BAD_ARG", brushError);
        }
        const math::Vector3 delta = end - start;
        const float horizontalLength = std::sqrt(delta.x * delta.x + delta.z * delta.z);
        if (!(horizontalLength > 0.001f)) {
            return OpResult::Err("BAD_ARG", "start and end are at the same horizontal position (the ramp direction is undefined).");
        }
        if (horizontalLength > 5000.0f) {
            return OpResult::Err("BAD_ARG", "The horizontal distance between start and end must be at most 5000 m.");
        }

        // 線分を包む円 (中点 + 半長 + radius) で重なる Terrain を拾う。多めに拾っても坂の外は変わらない。
        const math::Vector3 middle = (start + end) * 0.5f;
        const std::string restrictTo = args.GetString("node");
        std::vector<TerrainHit> hits =
            CollectTerrainsUnderBrush(*scene, middle, horizontalLength * 0.5f + brush.radius, restrictTo);
        if (hits.empty()) {
            return NoTerrainError(restrictTo, "No TerrainComponent overlaps the ramp range.",
                                  "The Terrain of the specified node does not overlap the ramp range: ");
        }

        std::vector<TerrainSnapshot> before;
        std::vector<TerrainSnapshot> after;
        OpData terrainIds = OpData::MakeArray();
        for (const TerrainHit& hit : hits) {
            before.push_back({ hit.go->instanceId, *hit.terrain });
            scene::TerrainComponent edited = *hit.terrain;
            ApplyTerrainRamp(edited,
                             ToTerrainLocal(hit.go->transform, start),
                             ToTerrainLocal(hit.go->transform, end),
                             brush);
            after.push_back({ hit.go->instanceId, std::move(edited) });
            terrainIds.Push(OpData(hit.go->instanceId));
        }
        OpData detail = OpData::MakeObject();
        detail.Set("terrains", std::move(terrainIds));
        detail.Set("length", OpData(horizontalLength));
        return DeferredResult(MakeTerrainEditCommand(scene, HistoryLabel(context, "Ramp Terrain"),
                                  std::move(before), std::move(after), context.ctx.markSceneDirty),
                              std::move(detail));
    };
    registry.Register(std::move(op));
}

/// @brief 穴を開ける / 埋める Operator。
/// @note 穴は三角形を作らないことで表すので、描画・物理・NavMesh が同じ holeData を読む。掘った後は navmesh.bake が要る。
void RegisterHoleOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeTerrainBrushOperator("terrain.hole", "Cut Terrain Hole",
        "Digs holes in cells whose centers fall inside the brush circle. erase=true fills the holes. navmesh.bake is needed after digging.",
        "Cut Terrain Hole");
    op.params = {
        NodeFilterParameter(),
        MakeParam("position", OpParamType::Vec3, "Brush center [x,y,z] (world coordinates)"),
        MakeParam("radius", OpParamType::Float, "Brush radius (greater than 0 and at most 500)"),
        MakeParam("erase", OpParamType::Bool, "true fills the holes"),
    };
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::Scene* scene = context.ctx.activeScene;
        if (scene == nullptr) {
            return OpResult::Err("NO_SCENE", "There is no active scene.");
        }
        if (!args.Has("position")) {
            return OpResult::Err("BAD_ARG", "position ([x,y,z] world coordinates) is required.");
        }
        const math::Vector3 center = args.GetVec3("position");
        TerrainBrush brush;
        if (args.Has("radius")) {
            brush.radius = args.GetFloat("radius");
        }
        if (!(brush.radius > 0.0f) || brush.radius > 500.0f) {
            return OpResult::Err("BAD_ARG", "radius must be greater than 0 and at most 500.");
        }
        const bool erase = args.GetBool("erase");

        const std::string restrictTo = args.GetString("node");
        std::vector<TerrainHit> hits = CollectTerrainsUnderBrush(*scene, center, brush.radius, restrictTo);
        if (hits.empty()) {
            return NoTerrainError(restrictTo, "No TerrainComponent overlaps that position.",
                                  "The Terrain of the specified node does not overlap the brush range: ");
        }

        std::vector<TerrainSnapshot> before;
        std::vector<TerrainSnapshot> after;
        OpData terrainIds = OpData::MakeArray();
        for (const TerrainHit& hit : hits) {
            scene::TerrainComponent edited = *hit.terrain;
            if (!ApplyTerrainHole(edited, hit.local, brush, !erase)) {
                continue;
            }
            before.push_back({ hit.go->instanceId, *hit.terrain });
            after.push_back({ hit.go->instanceId, std::move(edited) });
            terrainIds.Push(OpData(hit.go->instanceId));
        }
        if (after.empty()) {
            return OpResult::Err("NO_CHANGE", erase
                ? "There are no holes to erase in the brush range (only cells whose centers fall inside the circle are affected)."
                : "There are no cells to newly dig in the brush range (already holes, or radius is smaller than a cell).");
        }
        OpData detail = OpData::MakeObject();
        detail.Set("terrains", std::move(terrainIds));
        detail.Set("erase", OpData(erase));
        return DeferredResult(MakeTerrainEditCommand(scene,
                                  HistoryLabel(context, erase ? "Fill Terrain Holes" : "Cut Terrain Holes"),
                                  std::move(before), std::move(after), context.ctx.markSceneDirty),
                              std::move(detail));
    };
    registry.Register(std::move(op));
}

/// Terrain レイヤーへ .mat を割り当てる。Paint 前にレイヤーの中身を決めないと「塗ったのに見た目が変わらない (レイヤーが空)」になる。
void RegisterSetLayerMaterialOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeTerrainBrushOperator("terrain.set_layer_material", "Set Terrain Layer Material",
        "Assigns a .mat to a Terrain layer. If layer equals the layer count, it is appended at the end. Undo removes the added layer (for a replacement, it restores the old .mat).",
        "Set Terrain Layer Material");
    OpParam node = MakeParam("node", OpParamType::NodeId, "GameObject that has a TerrainComponent");
    node.required = true;
    op.params = {
        node,
        MakeParam("layer", OpParamType::Int, "Layer index (appended at the end if equal to the layer count)"),
        MakeParam("material", OpParamType::String, ".mat under projectRoot. Empty clears the layer"),
    };
    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        EditorContext& ctx = context.ctx;
        scene::Scene* scene = ctx.activeScene;
        if (scene == nullptr) {
            return OpResult::Err("NO_SCENE", "There is no active scene.");
        }
        const std::string id = args.GetString("node");
        scene::GameObject* go = scene->FindByGuid(id);
        if (go == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + id);
        }
        auto* terrain = go->GetComponent<scene::TerrainComponent>();
        if (terrain == nullptr) {
            return OpResult::Err("NOT_PRESENT", "TerrainComponent is not attached.");
        }
        // layer == 層数 は末尾への追加。Undo は追加した層を消す (差し替えなら旧 .mat へ戻す)。
        const int layerCount = terrain->LayerCount();
        const std::string layerRange = "0-" + std::to_string(layerCount);
        if (!args.Has("layer")) {
            return OpResult::Err("BAD_ARG", "layer (" + layerRange + "; " + std::to_string(layerCount) + " appends to the end) is required");
        }
        const int layer = args.GetInt("layer");
        if (layer < 0 || layer > layerCount) {
            return OpResult::Err("BAD_ARG", "layer must be in the range " + layerRange + " (" + std::to_string(layerCount) + " appends to the end)");
        }
        const bool appends = (layer == layerCount);
        if (appends && layerCount >= scene::TERRAIN_MAX_LAYERS) {
            return OpResult::Err("LAYER_LIMIT", "The layer count has reached the limit (" + std::to_string(scene::TERRAIN_MAX_LAYERS) + ").");
        }
        const std::string materialPath = args.GetString("material");
        if (!materialPath.empty()) {
            std::filesystem::path resolved;
            std::string relative;
            if (!ResolveProjectFile(ctx, materialPath, resolved, relative)
                || asset::ClassifyAssetExtension(util::path_util::ToUtf8(resolved.extension())) != asset::AssetKind::Material) {
                return OpResult::Err("BAD_PATH", "material must be a .mat under projectRoot.");
            }
            std::error_code ec;
            if (!std::filesystem::is_regular_file(resolved, ec)) {
                return OpResult::Err("MATERIAL_NOT_FOUND", "Material not found: " + relative);
            }
        }
        const std::string oldMaterial = appends ? std::string{} : terrain->layerMaterials[static_cast<size_t>(layer)];
        OpData detail = OpData::MakeObject();
        detail.Set("appended", OpData(appends));
        detail.Set("layerCount", OpData(appends ? layerCount + 1 : layerCount));

        const std::function<void()> markDirty = ctx.markSceneDirty;
        auto command = std::make_unique<LambdaCommand>(
            HistoryLabel(context, appends ? "Add Terrain Layer" : "Set Terrain Layer Material"),
            [scene, id, layer, materialPath, markDirty]() {
                if (scene::GameObject* g = scene->FindByGuid(id)) {
                    if (auto* t = g->GetComponent<scene::TerrainComponent>()) {
                        t->SetLayerMaterial(layer, materialPath);
                    }
                }
                if (markDirty) {
                    markDirty();
                }
            },
            [scene, id, layer, appends, oldMaterial, markDirty]() {
                if (scene::GameObject* g = scene->FindByGuid(id)) {
                    if (auto* t = g->GetComponent<scene::TerrainComponent>()) {
                        // 追加の取り消しは «末尾がまだこの層» のときだけ消す。後続の編集で並びが変わっていたら触らない。
                        if (!appends) {
                            t->SetLayerMaterial(layer, oldMaterial);
                        } else if (t->LayerCount() == layer + 1) {
                            t->RemoveLayer(layer);
                        }
                    }
                }
                if (markDirty) {
                    markDirty();
                }
            });
        return DeferredResult(std::move(command), std::move(detail));
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterTerrainBrushOperators(OperatorRegistry& registry)
{
    RegisterSculptOperator(registry);
    RegisterPaintOperator(registry);
    RegisterRampOperator(registry);
    RegisterHoleOperator(registry);
    RegisterSetLayerMaterialOperator(registry);
}

} // namespace fbzz::editor
