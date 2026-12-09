/// @file    TerrainFlowOperators.cpp
/// @brief   川の掘削と流路ネットワーク (カーブ・滝・水面) の Operator と集水解析。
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

std::string TerrainNetworkFingerprint(const scene::TerrainComponent& terrain, const scene::Transform& pose)
{
    asset::BakeFingerprint hash;
    hash.Add(static_cast<std::uint64_t>(terrain.columns));
    hash.Add(static_cast<std::uint64_t>(terrain.rows));
    hash.Add(std::array{terrain.cellSize, terrain.maxHeight, pose.worldPosition.x, pose.worldPosition.y, pose.worldPosition.z,
        pose.worldRotation.x, pose.worldRotation.y, pose.worldRotation.z, pose.worldRotation.w,
        pose.worldScale.x, pose.worldScale.y, pose.worldScale.z});
    hash.Add(terrain.heightData);
    hash.Add(terrain.holeData);
    hash.Add(terrain.splatIndices);
    hash.Add(terrain.splatWeights);
    hash.Add(static_cast<std::uint64_t>(terrain.enabled));
    hash.Add(terrain.terrainAssetPath);
    for (const auto& layer : terrain.layerMaterials) {
        hash.Add(layer);
    }
    return hash.Finish();
}

struct TerrainNetworkEdit {
    std::string guid; ///< 地形オブジェクトの GUID。
    std::uint64_t lifetime = 0; ///< 地形コンポーネントの寿命。
    std::string beforeFingerprint, afterFingerprint; ///< 適用前後の地形の指紋。競合の検出に使う。
    TerrainRiverCarvePlan before, after; ///< 適用前後の掘削計画。
    scene::TerrainHeightRegion heightRegion, splatRegion; ///< 高さとスプラットの変更範囲。
};

struct TerrainNetworkRiver {
    std::string guid; ///< 川オブジェクトの GUID。
    std::string name; ///< 川オブジェクトの名前。
    math::Vector3 origin; ///< 川オブジェクトの原点。ワールド座標 [m]。
    scene::WaterComponent water; ///< 川の水面コンポーネント。
    std::size_t firstSection = 0, lastSection = 0; ///< 川を構成する断面の範囲 (最初と最後)。
    std::uint64_t lifetime = 0; ///< 水面コンポーネントの寿命。
};

struct TerrainNetworkVisual {
    std::string guid, name; ///< 滝オブジェクトの GUID と名前。
    math::Vector3 position; ///< 滝オブジェクトの位置。ワールド座標 [m]。
    scene::WaterfallComponent waterfall; ///< 滝コンポーネント。
    std::array<math::Vector3, 4> banks; ///< 滝の両岸の位置。ワールド座標 [m]。
    std::size_t upstream = 0, downstream = 0; ///< 滝の上流側と下流側の川の、rivers 内の番号。
    std::uint64_t lifetime = 0; ///< 滝コンポーネントの寿命。
};

struct TerrainNetworkEditBatch {
    EditorContext* context; ///< 操作対象のエディターコンテキスト。
    std::uint64_t generation; ///< 計画時のレンダーシーン世代。
    std::vector<TerrainNetworkEdit> terrain; ///< 地形ごとの編集。
    std::vector<TerrainNetworkRiver> rivers; ///< 作成する川。
    std::vector<TerrainNetworkVisual> visuals; ///< 作成する滝。
};

bool BuildNetworkRivers(std::span<const TerrainRiverCarveSection> sections, const std::string& material,
    std::span<const std::size_t> waterfallLips, std::vector<TerrainNetworkRiver>& rivers)
{
    constexpr std::size_t MAX_RIVERS = 96;
    const auto makeStrip = [&](std::span<const TerrainRiverCarveSection> points, const TerrainRiverCarveSection* next,
        bool straightJoin, bool waterfallReach, TerrainNetworkRiver& river) {
        const auto& start = points.front();
        river.origin = {start.center.x, start.waterHeight, start.center.y};
        auto& water = river.water;
        water.surfaceShape = scene::WaterSurfaceShape::SPLINE_RIVER;
        water.splineSamplesPerSegment = 1;
        water.materialPath = material;
        water.splashEnabled = false;
        const auto addPoint = [&](const TerrainRiverCarveSection& point) {
            const auto position = math::Vector3{point.center.x, point.waterHeight, point.center.y} - river.origin;
            const float speed = waterfallReach ? std::clamp(std::sqrt(9.81f * point.depth) * 0.55f, 0.35f, 8.0f) : 1.0f;
            water.splinePoints.push_back({static_cast<std::uint32_t>(water.splinePoints.size() + 1), position,
                point.halfWidth * 2.0f, point.depth, speed});
            water.buoyancyDepth = (std::max)(water.buoyancyDepth, point.depth);
        };
        for (const auto& point : points) {
            addPoint(point);
        }
        if (next) {
            const auto& join = points.back();
            const auto delta = next->center - join.center;
            const float length = std::hypot(delta.x, delta.y);
            if (length <= 0.0f) {
                return false;
            }
            const float t = (std::min)(0.5f, join.halfWidth / length);
            auto center = join.center + delta * t;
            if (straightJoin) {
                // 下流の曲がりが帯を折り畳んでしまうときは、まっすぐな終端の重なりを、共有する川床の断面に収める。
                const auto incoming = join.center - points[points.size() - 2].center;
                const float incomingLength = std::hypot(incoming.x, incoming.y);
                if (incomingLength <= 0.0f) {
                    return false;
                }
                center = join.center + incoming * ((std::min)(t * length, incomingLength * 0.5f) / incomingLength);
            }
            addPoint({center, std::lerp(join.waterHeight, next->waterHeight, t),
                std::lerp(join.halfWidth, next->halfWidth, t), std::lerp(join.depth, next->depth, t)});
        }
        scene::Transform pose;
        pose.worldPosition = river.origin;
        scene::WaterSplineSnapshot snapshot;
        return scene::BuildWaterSplineSnapshot(water.surfaceShape, water.splinePoints, 1, pose, snapshot,
            water.buoyancyDepth, water.splineMeshCellSize);
    };
    const auto appendStrips = [&](std::size_t cursor, std::size_t end, const TerrainRiverCarveSection* continuation) {
        while (cursor + 1 < end) {
            if (rivers.size() == MAX_RIVERS) {
                return false;
            }
            std::size_t limit = (std::min)(end, cursor + scene::WATER_SPLINE_MAX_CONTROL_POINTS - 1);
            for (;;) {
                const auto points = sections.subspan(cursor, limit - cursor);
                const auto* next = limit < end ? &sections[limit] : continuation;
                const bool waterfallReach = (cursor > 0 && std::binary_search(waterfallLips.begin(), waterfallLips.end(), cursor - 1))
                    || std::binary_search(waterfallLips.begin(), waterfallLips.end(), limit - 1);
                TerrainNetworkRiver river;
                bool valid = makeStrip(points, next, false, waterfallReach, river);
                if (!valid && next && points.size() == 2) {
                    river = {};
                    valid = makeStrip(points, next, true, waterfallReach, river);
                }
                if (valid) {
                    river.name = "Flow River " + std::to_string(rivers.size() + 1);
                    river.firstSection = cursor;
                    river.lastSection = limit - 1;
                    rivers.push_back(std::move(river));
                    break;
                }
                if (points.size() == 2) {
                    return false;
                }
                limit = cursor + (std::max)(std::size_t{2}, points.size() / 2);
            }
            cursor = limit - 1;
        }
        return true;
    };
    for (std::size_t begin = 0; begin < sections.size();) {
        std::size_t end = begin + 1;
        while (end < sections.size() && !sections[end].beginsReach) {
            ++end;
        }
        const TerrainRiverCarveSection* continuation = nullptr;
        if (sections[begin].openEnd) {
            const auto downstream = std::find_if(sections.begin(), sections.end(), [&](const auto& point) {
                return point.beginsReach && point.center == sections[end - 1].center;
            });
            if (downstream == sections.end() || downstream + 1 == sections.end()) {
                return false;
            }
            continuation = &*(downstream + 1);
        }
        auto cursor = begin;
        for (const auto lip : waterfallLips) {
            if (lip < begin || lip >= end) {
                continue;
            }
            // 崖の上下の水は引き続き問い合わせられる。落ちる水のカーテンは見た目だけのジオメトリ。
            if (!appendStrips(cursor, lip + 1, nullptr)) {
                return false;
            }
            cursor = lip + 1;
        }
        if (!appendStrips(cursor, end, continuation)) {
            return false;
        }
        begin = end;
    }
    return true;
}

bool PlanNetworkWaterfall(std::size_t lip, std::vector<TerrainNetworkRiver>& rivers,
    const std::function<float(const math::Vector3&)>& ground, TerrainNetworkVisual& out)
{
    const auto upper = std::find_if(rivers.begin(), rivers.end(), [&](const auto& river) { return river.lastSection == lip; });
    const auto lower = std::find_if(rivers.begin(), rivers.end(), [&](const auto& river) { return river.firstSection == lip + 1; });
    if (upper == rivers.end() || lower == rivers.end()) {
        return false;
    }
    const auto getSection = [](const TerrainNetworkRiver& river, bool atStart, scene::WaterfallSection& section) {
        scene::Transform pose;
        pose.worldPosition = river.origin;
        scene::WaterSplineSnapshot snapshot;
        return scene::BuildWaterSplineSnapshot(river.water.surfaceShape, river.water.splinePoints,
            river.water.splineSamplesPerSegment, pose, snapshot, river.water.buoyancyDepth, 100.0f)
            && scene::GetWaterfallRiverSection(snapshot, atStart, !atStart, section);
    };
    scene::WaterfallGeometry geometry;
    if (!getSection(*upper, false, geometry.source) || !getSection(*lower, true, geometry.receiver)) {
        return false;
    }
    scene::MeshBuilder mesh;
    if (!scene::BuildWaterfallGeometry(geometry, ground, mesh)) {
        geometry.rockAttached = true;
        if (!scene::BuildWaterfallGeometry(geometry, ground, mesh)) {
            return false;
        }
    }
    out.upstream = static_cast<std::size_t>(upper - rivers.begin());
    out.downstream = static_cast<std::size_t>(lower - rivers.begin());
    out.position = math::Vector3::Lerp(geometry.source.left, geometry.source.right, 0.5f);
    out.banks = {geometry.source.left, geometry.source.right, geometry.receiver.left, geometry.receiver.right};
    out.waterfall.rockAttached = geometry.rockAttached;
    return true;
}

bool ApplyTerrainNetworkBatch(TerrainNetworkEditBatch& batch, bool apply, std::string& reason)
{
    auto& ctx = *batch.context;
    auto* world = ctx.activeScene;
    if (!world || world->GetRenderSceneGeneration() != batch.generation
        || (ctx.playMode && !ctx.playMode->IsInEditor())) {
        reason = "The edit scene changed.";
        return false;
    }
    scene::FlushWorldTransforms(*world);
    std::vector<scene::TerrainComponent*> terrains;
    for (const auto& edit : batch.terrain) {
        auto* owner = world->FindByGuid(edit.guid);
        auto* terrain = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
        if (!terrain || !owner->activeInHierarchy() || ctx.IsLocked(owner->GetID())
            || world->GetComponentLifetime<scene::TerrainComponent>(owner->GetID()) != edit.lifetime
            || TerrainNetworkFingerprint(*terrain, owner->transform) != (apply ? edit.beforeFingerprint : edit.afterFingerprint)) {
            reason = "A terrain tile changed after the network was prepared.";
            return false;
        }
        terrains.push_back(terrain);
    }
    if (apply && !world->CanCreateGameObjects(batch.rivers.size() + batch.visuals.size())) {
        reason = "The scene has insufficient room for the rivers and waterfalls.";
        return false;
    }
    std::vector<scene::EntityID> waterNodes;
    for (auto& river : batch.rivers) {
        auto* owner = world->FindByGuid(river.guid);
        if (apply) {
            if (owner) {
                reason = "A planned river GUID already exists.";
                return false;
            }
            continue;
        }
        auto* water = owner ? owner->GetComponent<scene::WaterComponent>() : nullptr;
        // Undo で削除する川は、同じルートオブジェクトと作成時の値を保持している必要がある。
        constexpr char RIVER_EDITED[] = "A generated river was edited.";
        if (!water || ctx.IsLocked(owner->GetID()) || owner->GetParent() || owner->GetChildCount()) {
            reason = RIVER_EDITED;
            return false;
        }
        const bool propertiesChanged = !owner->activeSelf() || owner->name != river.name
            || owner->tag != "Untagged" || owner->layer != 0 || !owner->prefabAssetPath.empty();
        if (propertiesChanged) {
            reason = RIVER_EDITED;
            return false;
        }
        const bool transformChanged = owner->transform.position != river.origin
            || owner->transform.rotation != math::Quaternion::Identity() || owner->transform.scale != math::Vector3::ONE;
        if (transformChanged || world->GetComponentLifetime<scene::WaterComponent>(owner->GetID()) != river.lifetime) {
            reason = RIVER_EDITED;
            return false;
        }
        bool extraComponent = false;
        scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
            if constexpr (!std::is_same_v<T, scene::WaterComponent>) {
                extraComponent |= owner->GetComponent<T>() != nullptr;
            }
        });
        auto authored = *water;
        if (extraComponent || scene::SerializeReflected(authored) != scene::SerializeReflected(river.water)) {
            reason = "A generated river's components were edited.";
            return false;
        }
        waterNodes.push_back(owner->GetID());
    }
    for (auto& visual : batch.visuals) {
        auto* owner = world->FindByGuid(visual.guid);
        if (apply) {
            if (owner) {
                reason = "A planned waterfall GUID already exists.";
                return false;
            }
            continue;
        }
        auto* waterfall = owner ? owner->GetComponent<scene::WaterfallComponent>() : nullptr;
        // 滝の子オブジェクトは許容し、後で WaterfallPart か確認する。
        constexpr char WATERFALL_EDITED[] = "A generated waterfall was edited.";
        if (!waterfall || ctx.IsLocked(owner->GetID()) || owner->GetParent()) {
            reason = WATERFALL_EDITED;
            return false;
        }
        const bool propertiesChanged = !owner->activeSelf() || owner->name != visual.name
            || owner->tag != "Untagged" || owner->layer != 0 || !owner->prefabAssetPath.empty();
        if (propertiesChanged) {
            reason = WATERFALL_EDITED;
            return false;
        }
        const bool transformChanged = owner->transform.position != visual.position
            || owner->transform.rotation != math::Quaternion::Identity() || owner->transform.scale != math::Vector3::ONE;
        if (transformChanged || world->GetComponentLifetime<scene::WaterfallComponent>(owner->GetID()) != visual.lifetime) {
            reason = WATERFALL_EDITED;
            return false;
        }
        bool extraComponent = false;
        scene::ForEachRegisteredComponent([&]<typename T, typename Registration>() {
            if constexpr (!std::is_same_v<T, scene::WaterfallComponent>) {
                extraComponent |= owner->GetComponent<T>() != nullptr;
            }
        });
        for (int child = 0; child < owner->GetChildCount(); ++child) {
            auto* object = owner->GetChild(child);
            extraComponent |= object && !object->GetComponent<scene::WaterfallPart>();
        }
        if (extraComponent || scene::SerializeReflected(*waterfall) != scene::SerializeReflected(visual.waterfall)) {
            reason = "A generated waterfall's components were edited.";
            return false;
        }
        waterNodes.push_back(owner->GetID());
    }
    if (apply) {
        for (auto& river : batch.rivers) {
            auto* owner = world->TryCreateGameObject(river.name);
            if (!owner) {
                world->DestroyGameObjects(waterNodes);
                reason = "Could not create the river network.";
                return false;
            }
            owner->instanceId = river.guid;
            owner->transform.position = river.origin;
            owner->AddComponent<scene::WaterComponent>(river.water);
            river.lifetime = world->GetComponentLifetime<scene::WaterComponent>(owner->GetID());
            waterNodes.push_back(owner->GetID());
        }
        for (auto& visual : batch.visuals) {
            auto* owner = world->TryCreateGameObject(visual.name);
            if (!owner) {
                world->DestroyGameObjects(waterNodes);
                reason = "Could not create the waterfalls.";
                return false;
            }
            owner->instanceId = visual.guid;
            owner->transform.position = visual.position;
            owner->AddComponent<scene::WaterfallComponent>(visual.waterfall);
            visual.lifetime = world->GetComponentLifetime<scene::WaterfallComponent>(owner->GetID());
            waterNodes.push_back(owner->GetID());
        }
    } else {
        world->DestroyGameObjects(waterNodes);
    }
    for (std::size_t i = 0; i < terrains.size(); ++i) {
        auto& edit = batch.terrain[i];
        auto& terrain = *terrains[i];
        ApplyRiverCarvePlan(terrain, apply ? edit.after : edit.before);
        if (!edit.heightRegion.Empty()) {
            terrain.RequestHeightPreview(edit.heightRegion);
            terrain.colliderDirty = true;
        }
        terrain.RequestSplatPreview(edit.splatRegion);
        if (apply && edit.afterFingerprint.empty()) {
            const auto* owner = world->FindByGuid(edit.guid);
            edit.afterFingerprint = TerrainNetworkFingerprint(terrain, owner->transform);
        }
    }
    scene::FlushWorldTransforms(*world);
    if (ctx.markSceneDirty) {
        ctx.markSceneDirty();
    }
    reason.clear();
    return true;
}

} // namespace

namespace terrain_ops {

void ApplyRiverCarvePlan(scene::TerrainComponent& terrain, const TerrainRiverCarvePlan& plan)
{
    for (const auto& vertex : plan.vertices) {
        terrain.heightData[vertex.index] = vertex.normalizedHeight;
    }
    for (const auto& material : plan.materials) {
        std::copy(material.indices.begin(), material.indices.end(), terrain.splatIndices.data() + material.offset);
        std::copy(material.weights.begin(), material.weights.end(), terrain.splatWeights.data() + material.offset);
    }
}

TerrainFlowCarveSettings ReadFlowCarveSettings(const OpArgs& args, const scene::GameObject& owner)
{
    TerrainFlowCarveSettings settings;
    settings.region = ReadFlowRegion(args, owner, 512.0f);
    settings.minArea = args.GetFloat("minArea", settings.minArea);
    settings.depthScale = args.GetFloat("depthScale", settings.depthScale);
    auto& bed = settings.bed;
    bed.bankWidth = args.GetFloat("bankWidth", bed.bankWidth);
    bed.maxCut = args.GetFloat("maxCut", bed.maxCut);
    bed.bankLayer = args.GetInt("rockLayer", -1);
    bed.gentleBankLayer = args.GetInt("gravelLayer", -1);
    bed.protectedLayer = args.GetInt("protectedLayer", -1);
    bed.gentleGrade = args.GetFloat("gentleGrade", bed.gentleGrade);
    bed.depositHeight = args.GetFloat("depositHeight", bed.depositHeight);
    return settings;
}

OpResult RunTerrainFlowCarve(OpContext& context, const OpArgs& args, bool preview)
{
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    if (!owner || (!preview && context.ctx.IsLocked(owner->GetID()))) {
        return OpResult::Err("NO_TERRAIN", "Select an editable terrain.");
    }
    auto& world = *context.ctx.activeScene;
    scene::FlushWorldTransforms(world);
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveMapSurfaces(world, *owner, args, surfaces)) {
        return OpResult::Err("BAD_TERRAIN_TILES", "Select up to 16 active terrain tiles.");
    }
    const auto settings = ReadFlowCarveSettings(args, *owner);
    const auto& bed = settings.bed;
    const auto& terrain = *surfaces.front().terrain;
    for (const int layer : {bed.bankLayer, bed.gentleBankLayer, bed.protectedLayer})
        if (layer < -1 || layer >= terrain.LayerCount()) {
            return OpResult::Err("BAD_LAYER", "Choose existing terrain layers or -1.");
        }
    TerrainRiverCarvePlan plan;
    std::string diagnostic;
    int reaches = 0;
    if (!PlanTerrainFlowCarve(surfaces, settings, plan, reaches, diagnostic)) {
        return OpResult::Err("FLOW_CARVE_FAILED", diagnostic);
    }
    auto data = OpData::MakeObject();
    data.Set("reaches", reaches);
    data.Set("analysisSpacing", plan.analysisSpacing);
    data.Set("changedVertices", static_cast<std::int64_t>(plan.vertices.size()));
    data.Set("paintedVertices", static_cast<std::int64_t>(plan.materials.size()));
    data.Set("protectedVertices", static_cast<std::int64_t>(plan.protectedVertices));
    data.Set("deepestCut", plan.deepestCut);
    data.Set("highestDeposit", plan.highestDeposit);
    const bool withinLimit = plan.deepestCut <= bed.maxCut;
    data.Set("withinLimit", withinLimit);
    if (preview || (plan.vertices.empty() && plan.materials.empty())) {
        auto result = OpResult::Data(std::move(data));
        result.noChange = !preview;
        result.message = preview ? "Flow channel preview generated" : "No channel edits match the current settings";
        return result;
    }
    if (!withinLimit) {
        auto result = OpResult::Err("FLOW_CUT_LIMIT", "The proposed excavation exceeds the maximum cut.");
        result.data = std::move(data);
        return result;
    }
    auto after = terrain;
    ApplyRiverCarvePlan(after, plan);
    auto result = CommitTerrain(context, *owner, std::move(after), "Carve Terrain Flow Channels", !plan.vertices.empty());
    result.data = std::move(data);
    return result;
}

OpResult RunTerrainFlowNetwork(OpContext& context, const OpArgs& args, bool preview)
{
    if (!preview && !context.undo.IsRecordingEnabled()) {
        return OpResult::Err("UNDO_REQUIRED", "Enable Undo recording before applying a flow network.");
    }
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    if (!owner) {
        return OpResult::Err("NO_TERRAIN", "Select an editable terrain.");
    }
    auto& world = *context.ctx.activeScene;
    scene::FlushWorldTransforms(world);
    std::vector<TerrainAnalysisSurface> surfaces;
    if (!ResolveMapSurfaces(world, *owner, args, surfaces)) {
        return OpResult::Err("BAD_TERRAIN_TILES", "Select up to 16 active terrain tiles.");
    }
    std::vector<std::pair<std::string, scene::EntityID>> owners;
    for (const auto id : world.GetEntities<scene::TerrainComponent>()) {
        const auto* node = world.GetGameObject(id);
        if (node && std::any_of(surfaces.begin(), surfaces.end(), [&](const auto& surface) { return surface.pose == &node->transform; })) {
            owners.emplace_back(node->instanceId, id);
        }
    }
    std::sort(owners.begin(), owners.end(), [&](const auto& a, const auto& b) {
        if ((a.second == owner->GetID()) != (b.second == owner->GetID())) {
            return a.second == owner->GetID();
        }
        return a.first < b.first;
    });
    if (owners.size() != surfaces.size()) {
        return OpResult::Err("BAD_TERRAIN_TILES", "Could not identify the terrain tiles.");
    }
    surfaces.clear();
    auto batch = std::make_shared<TerrainNetworkEditBatch>();
    batch->context = &context.ctx;
    batch->generation = world.GetRenderSceneGeneration();
    asset::BakeFingerprint token;
    token.Add("fbzz.terrain.flow.network.v3");
    token.Add(batch->generation);
    token.Add(static_cast<std::uint64_t>(context.undo.GetRevision()));
    for (const auto& [guid, id] : owners) {
        const auto* node = world.GetGameObject(id);
        const auto* terrain = world.GetComponent<scene::TerrainComponent>(id);
        if (context.ctx.IsLocked(id) || node->IsRuntimeGenerated()) {
            return OpResult::Err("LOCKED_TERRAIN", "Unlock the participating terrain tiles before preparing a network.");
        }
        auto& edit = batch->terrain.emplace_back();
        edit.guid = guid;
        edit.lifetime = world.GetComponentLifetime<scene::TerrainComponent>(id);
        edit.beforeFingerprint = TerrainNetworkFingerprint(*terrain, node->transform);
        token.Add(guid);
        token.Add(edit.lifetime);
        token.Add(edit.beforeFingerprint);
        surfaces.push_back({terrain, &node->transform});
    }
    const auto settings = ReadFlowCarveSettings(args, *owner);
    const auto& bed = settings.bed;
    auto material = args.GetString("waterMaterial");
    if (material.empty()) {
        const auto presets = WaterMaterialPresets();
        const auto river = std::find_if(presets.begin(), presets.end(), [](const auto& preset) { return std::string_view(preset.label) == "River"; });
        if (river != presets.end()) {
            material = river->path;
        }
    }
    token.Add(material);
    const bool buildWaterfalls = args.GetBool("buildWaterfalls", false);
    const float waterfallDrop = args.GetFloat("waterfallMinDrop", DEFAULT_WATERFALL_DROP);
    const float waterfallGrade = args.GetFloat("waterfallMinGrade", DEFAULT_WATERFALL_GRADE);
    if (buildWaterfalls && (!std::isfinite(waterfallDrop) || waterfallDrop < 0.5f || waterfallDrop > 1000.0f
        || !std::isfinite(waterfallGrade) || waterfallGrade < 0.25f || waterfallGrade > 10.0f)) {
        return OpResult::Err("BAD_WATERFALL_RULE", "Check the minimum waterfall drop and rise/run ratio.");
    }
    token.Add(static_cast<std::uint64_t>(buildWaterfalls));
    if (buildWaterfalls) {
        token.Add(std::array{waterfallDrop, waterfallGrade});
    }
    std::vector<scene::WaterSplineSnapshot> sourceLakes;
    if (buildWaterfalls) {
        std::map<std::string, scene::EntityID> lakeOwners;
        for (const auto id : world.GetEntities<scene::WaterComponent>()) {
            const auto* node = world.GetGameObject(id);
            const auto* water = world.GetComponent<scene::WaterComponent>(id);
            if (node && water && node->activeInHierarchy() && water->enabled && !water->farOceanEnabled
                && IsLakeSurface(water->surfaceShape)) {
                lakeOwners.emplace(node->instanceId, id);
            }
        }
        for (const auto& [guid, id] : lakeOwners) {
            auto* node = world.GetGameObject(id);
            auto* water = world.GetComponent<scene::WaterComponent>(id);
            scene::WaterControlPointSnapshot controls;
            scene::WaterSplineSnapshot snapshot;
            if (!BuildAuthoredWater(*node, *water, controls, snapshot)) {
                continue;
            }
            token.Add(guid);
            token.Add(snapshot.signature);
            sourceLakes.push_back(std::move(snapshot));
        }
    }
    token.Add(std::array{settings.region.center.x, settings.region.center.z, settings.region.size, settings.minArea, settings.depthScale,
        bed.bankWidth, bed.maxCut, bed.gentleGrade, bed.depositHeight});
    for (const int layer : {bed.bankLayer, bed.gentleBankLayer, bed.protectedLayer}) {
        token.Add(static_cast<std::uint64_t>(static_cast<std::int64_t>(layer) + 1));
    }
    const auto expected = token.Finish();
    if (!preview && args.GetString("expected") != expected) {
        return OpResult::Err("STALE_PREVIEW", "The scene or settings changed. Generate a new network preview.");
    }

    TerrainFlowNetworkPlan plan;
    std::string diagnostic;
    if (!PlanTerrainFlowNetwork(surfaces, settings, plan, diagnostic, sourceLakes)) {
        return OpResult::Err("FLOW_NETWORK_FAILED", diagnostic);
    }
    auto waterfallLips = buildWaterfalls ? FindTerrainWaterfallLips(plan.sections, waterfallDrop, waterfallGrade)
        : std::vector<std::size_t>{};
    if (waterfallLips.size() > 32) {
        return OpResult::Err("WATERFALL_LIMIT", "Too many cliff drops. Raise the waterfall thresholds or shrink the region.");
    }
    const auto candidateCount = waterfallLips.size();
    const auto plannedGround = [&](const math::Vector3& point) {
        float height = -std::numeric_limits<float>::infinity();
        for (std::size_t i = 0; i < surfaces.size(); ++i) {
            scene::TerrainSurfaceSample sample;
            if (scene::TrySampleTerrainWorld(*surfaces[i].terrain, *surfaces[i].pose,
                    point.x, point.z, sample, plan.tiles[i].vertices)) {
                height = (std::max)(height, sample.position.y);
            }
        }
        return height;
    };
    for (;;) {
        batch->rivers.clear();
        batch->visuals.clear();
        if (!BuildNetworkRivers(plan.sections, material, waterfallLips, batch->rivers)) {
            return OpResult::Err("FLOW_WATER_FAILED", "A reach cannot form a valid Spline River. Narrow the drainage selection or raise the catchment threshold.");
        }
        const auto remove = std::remove_if(waterfallLips.begin(), waterfallLips.end(), [&](std::size_t lip) {
            TerrainNetworkVisual visual;
            if (!PlanNetworkWaterfall(lip, batch->rivers, plannedGround, visual)) {
                return true;
            }
            visual.name = "Flow Waterfall " + std::to_string(batch->visuals.size() + 1);
            batch->visuals.push_back(std::move(visual));
            return false;
        });
        if (remove == waterfallLips.end()) {
            break;
        }
        waterfallLips.erase(remove, waterfallLips.end());
    }
    auto data = OpData::MakeObject();
    data.Set("expected", expected);
    data.Set("tileCount", static_cast<int>(surfaces.size()));
    data.Set("riverCount", static_cast<int>(batch->rivers.size()));
    data.Set("waterfallCount", static_cast<int>(waterfallLips.size()));
    data.Set("sourceLakeCount", static_cast<int>(sourceLakes.size()));
    data.Set("sourceOutletCount", plan.sourceOutletCount);
    data.Set("rejectedWaterfallCount", static_cast<int>(candidateCount - waterfallLips.size()));
    data.Set("analysisSpacing", plan.analysisSpacing);
    std::size_t vertexCount = 0, protectedCount = 0;
    float deepestCut = 0.0f, highestDeposit = 0.0f;
    for (const auto& tile : plan.tiles) {
        vertexCount += tile.vertices.size();
        protectedCount += tile.protectedIndices.size();
        deepestCut = (std::max)(deepestCut, tile.deepestCut);
        highestDeposit = (std::max)(highestDeposit, tile.highestDeposit);
    }
    data.Set("changedVertices", static_cast<std::int64_t>(vertexCount));
    data.Set("protectedVertices", static_cast<std::int64_t>(protectedCount));
    data.Set("deepestCut", deepestCut);
    data.Set("highestDeposit", highestDeposit);
    data.Set("withinLimit", deepestCut <= bed.maxCut);
    if (preview) {
        constexpr std::size_t POINTS_PER_KIND = 576;
        const auto stride = (std::max)(std::size_t{1}, (vertexCount + POINTS_PER_KIND - 1) / POINTS_PER_KIND);
        const auto protectedStride = (std::max)(std::size_t{1}, (protectedCount + POINTS_PER_KIND - 1) / POINTS_PER_KIND);
        auto cut = OpData::MakeArray(), deposit = OpData::MakeArray(), protect = OpData::MakeArray(), lines = OpData::MakeArray();
        std::size_t cutCount = 0, depositCount = 0, protectedSamples = 0;
        for (std::size_t i = 0; i < surfaces.size(); ++i) {
            const auto& terrain = *surfaces[i].terrain;
            const auto& pose = *surfaces[i].pose;
            const auto position = [&](std::size_t index) {
                return ToTerrainWorld(pose, {static_cast<float>(index % terrain.columns) * terrain.cellSize,
                    terrain.heightData[index] * terrain.maxHeight, static_cast<float>(index / terrain.columns) * terrain.cellSize});
            };
            for (const auto& vertex : plan.tiles[i].vertices) {
                if (vertex.normalizedHeight < terrain.heightData[vertex.index]) {
                    if (cutCount++ % stride == 0) {
                        cut.Push(position(vertex.index));
                    }
                } else if (depositCount++ % stride == 0) {
                    deposit.Push(position(vertex.index));
                }
            }
            for (const auto index : plan.tiles[i].protectedIndices)
                if (protectedSamples++ % protectedStride == 0) {
                    protect.Push(position(index));
                }
        }
        for (const auto& river : batch->rivers) {
            auto line = OpData::MakeArray();
            for (const auto& point : river.water.splinePoints) {
                line.Push(river.origin + point.localPosition);
            }
            lines.Push(std::move(line));
        }
        data.Set("cut", std::move(cut));
        data.Set("deposit", std::move(deposit));
        data.Set("protected", std::move(protect));
        data.Set("waterLines", std::move(lines));
        auto waterfallLines = OpData::MakeArray();
        for (const auto lip : waterfallLips) {
            auto line = OpData::MakeArray();
            for (const auto index : {lip, lip + 1}) {
                const auto& p = plan.sections[index];
                line.Push(math::Vector3{p.center.x, p.waterHeight, p.center.y});
            }
            waterfallLines.Push(std::move(line));
        }
        data.Set("waterfallLines", std::move(waterfallLines));
        auto sections = OpData::MakeArray();
        for (const auto& waterfall : batch->visuals) for (std::size_t index : {0u, 2u}) {
            auto line = OpData::MakeArray();
            line.Push(waterfall.banks[index]);
            line.Push(waterfall.banks[index + 1]);
            sections.Push(std::move(line));
        }
        data.Set("waterfallSections", std::move(sections));
        auto result = OpResult::Data(std::move(data));
        result.message = "Flow network preview generated";
        return result;
    }
    if (deepestCut > bed.maxCut) {
        return OpResult::Err("FLOW_CUT_LIMIT", "The proposed excavation exceeds the maximum cut.");
    }
    if (batch->rivers.empty()) {
        auto result = OpResult::Data(std::move(data));
        result.noChange = true;
        result.message = "No channels match the selected catchment.";
        return result;
    }
    for (std::size_t i = 0; i < surfaces.size(); ++i) {
        const auto& terrain = *surfaces[i].terrain;
        auto& edit = batch->terrain[i];
        edit.after = std::move(plan.tiles[i]);
        edit.after.protectedIndices.clear();
        const auto include = [&](scene::TerrainHeightRegion& region, std::size_t index) {
            const int x = static_cast<int>(index % terrain.columns), z = static_cast<int>(index / terrain.columns);
            region.Include({x, z, x, z});
        };
        for (const auto& vertex : edit.after.vertices) {
            edit.before.vertices.push_back({vertex.index, terrain.heightData[vertex.index]});
            include(edit.heightRegion, vertex.index);
        }
        for (const auto& materialEdit : edit.after.materials) {
            auto old = materialEdit;
            std::copy_n(terrain.splatIndices.data() + old.offset, scene::TERRAIN_SPLAT_SLOTS, old.indices.begin());
            std::copy_n(terrain.splatWeights.data() + old.offset, scene::TERRAIN_SPLAT_SLOTS, old.weights.begin());
            edit.before.materials.push_back(old);
            include(edit.splatRegion, old.offset / scene::TERRAIN_SPLAT_SLOTS);
        }
    }
    auto riverIds = OpData::MakeArray();
    for (auto& river : batch->rivers) {
        river.guid = asset::AssetDatabase::GenerateGuid();
        riverIds.Push(river.guid);
    }
    data.Set("rivers", std::move(riverIds));
    auto waterfallIds = OpData::MakeArray();
    for (auto& visual : batch->visuals) {
        visual.guid = asset::AssetDatabase::GenerateGuid();
        visual.waterfall.upstream.guid = batch->rivers[visual.upstream].guid;
        visual.waterfall.downstream.guid = batch->rivers[visual.downstream].guid;
        waterfallIds.Push(visual.guid);
    }
    data.Set("waterfallVisuals", std::move(waterfallIds));
    auto command = std::make_unique<CheckedLambdaCommand>("Build Terrain Flow Network", [batch](std::string& reason) { return ApplyTerrainNetworkBatch(*batch, true, reason); }, [batch](std::string& reason) { return ApplyTerrainNetworkBatch(*batch, false, reason); });
    if (!command->TryExecute(diagnostic)) {
        return OpResult::Err("FLOW_NETWORK_CONFLICT", diagnostic);
    }
    std::vector<scene::WorldCellBounds> pcgBounds;
    for (const auto& edit : batch->terrain) {
        auto* tile = world.FindByGuid(edit.guid);
        const auto* terrain = tile->GetComponent<scene::TerrainComponent>();
        auto region = edit.heightRegion;
        region.Include(edit.splatRegion);
        CollectTerrainPcgBounds(*tile, *terrain, region, pcgBounds);
    }
    // 掘削で川床が元の高さのままでも、川によって濡れ具合は変わりうる。
    for (const auto& river : batch->rivers) {
        scene::Transform pose;
        pose.worldPosition = river.origin;
        scene::WaterSplineSnapshot snapshot;
        if (scene::BuildWaterSplineSnapshot(river.water.surfaceShape, river.water.splinePoints,
                river.water.splineSamplesPerSegment, pose, snapshot, river.water.buoyancyDepth, 100.0f)) {
            pcgBounds.push_back({snapshot.worldBoundsMin, snapshot.worldBoundsMax});
        }
    }
    auto result = OpResult::Data(std::move(data));
    result.command = RefreshTerrainPcg(context, pcgBounds, std::move(command));
    result.message = "Built the river network and channel beds";
    return result;
}

OpResult CarveTerrainRiver(OpContext& context, const OpArgs& args, bool preview)
{
    auto* river = ResolveTerrainNode(context, args.GetString("node"));
    auto* ground = ResolveTerrainNode(context, args.GetString("terrain"));
    auto* water = river ? river->GetComponent<scene::WaterComponent>() : nullptr;
    const auto* terrain = ground ? ground->GetComponent<scene::TerrainComponent>() : nullptr;
    if (!terrain || !terrain->enabled || !ground->activeInHierarchy() || (!preview && context.ctx.IsLocked(ground->GetID()))) {
        return OpResult::Err("NO_TERRAIN", "Specify the target Terrain.");
    }
    if (!water || !water->enabled || !river->activeInHierarchy() || water->farOceanEnabled
        || !IsRiverSurface(water->surfaceShape)) {
        return OpResult::Err("NO_RIVER", "Specify a valid Spline River.");
    }
    scene::FlushWorldTransforms(*context.ctx.activeScene);
    scene::WaterControlPointSnapshot controls;
    scene::WaterSplineSnapshot mesh;
    std::vector<RiverSection> outline;
    if (!BuildAuthoredWater(*river, *water, controls, mesh)
        || !MakeRiverSections(mesh, std::numeric_limits<float>::max(), false, outline)) {
        return OpResult::Err("INVALID_RIVER", "Cannot create a water surface from the river control points.");
    }
    std::vector<TerrainRiverCarveSection> sections;
    sections.reserve(outline.size());
    for (const auto& section : outline) {
        const auto center = section.Center();
        scene::WaterSplineSample sample;
        if (!scene::TrySampleWaterSpline(mesh, center.x, center.y, sample)) {
            return OpResult::Err("INVALID_RIVER", "Cannot get the height and water depth from the river center.");
        }
        sections.push_back({center, sample.baseHeight, static_cast<float>(0.5 * DistanceXZ(section.left, section.right)), sample.depth});
    }
    const TerrainRiverCarveSettings defaults;
    const TerrainRiverCarveSettings settings{
        args.GetFloat("bankWidth", defaults.bankWidth), args.GetFloat("bankRise", defaults.bankRise),
        args.GetFloat("endFade", defaults.endFade), args.GetFloat("maxCut", defaults.maxCut),
        args.GetInt("bankLayer", defaults.bankLayer), args.GetInt("protectedLayer", defaults.protectedLayer)};
    TerrainRiverCarvePlan plan;
    if (!PlanTerrainRiverCarve(*terrain, ground->transform, sections, settings, plan)) {
        return OpResult::Err("BAD_RIVER_CARVE", "Check the transform, the carve range, the terrain height range and the material layers.");
    }

    auto data = OpData::MakeObject();
    data.Set("changedVertices", static_cast<int64_t>(plan.vertices.size()));
    data.Set("paintedVertices", static_cast<int64_t>(plan.materials.size()));
    data.Set("protectedVertices", static_cast<int64_t>(plan.protectedVertices));
    data.Set("deepestCut", plan.deepestCut);
    data.Set("maxCut", settings.maxCut);
    data.Set("withinLimit", plan.deepestCut <= settings.maxCut);
    if (preview) {
        return OpResult::Data(std::move(data));
    }
    if (plan.deepestCut > settings.maxCut) {
        auto result = OpResult::Err("RIVER_CUT_LIMIT", "The carving exceeds the maximum cut depth.");
        result.data = std::move(data);
        return result;
    }
    if (plan.vertices.empty() && plan.materials.empty()) {
        auto result = OpResult::Data(std::move(data));
        result.noChange = true;
        return result;
    }
    auto after = *terrain;
    ApplyRiverCarvePlan(after, plan);
    auto result = CommitTerrain(context, *ground, std::move(after), "Carve Terrain River Bed", !plan.vertices.empty());
    result.data = std::move(data);
    return result;
}

/// @brief terrain.drainage.inspect を登録する。
void RegisterTerrainDrainageOperator(OperatorRegistry& registry)
{
    EditorOperator drainage;
    drainage.id = "terrain.drainage.inspect";
    drainage.label = "Inspect Terrain Drainage";
    drainage.category = "Terrain";
    drainage.desc = "Computes the catchment area, downstream direction and basin outlets of the terrain.";
    drainage.kind = OpKind::Query;
    drainage.params = {
        TerrainParameter("node", OpParamType::NodeId, "Target terrain. Defaults to the selected one", std::string{}),
        TerrainParameter("seed", OpParamType::Vec3, "World XZ at the center of the analysis"),
        TerrainParameter("maxEdges", OpParamType::Int, "Maximum number of flow paths to return", 512)};
    AddRuleRange(drainage, "width", "X width of the analysis [m]", 120.0f, 0.1f, 100000.0f);
    AddRuleRange(drainage, "depth", "Z width of the analysis [m]", 120.0f, 0.1f, 100000.0f);
    AddRuleRange(drainage, "spacing", "Grid spacing [m]", 2.0f, 0.1f, 100000.0f);
    AddRuleRange(drainage, "minArea", "Minimum catchment area to display [m2]", 16.0f, 0.0f, 1.0e12f);
    drainage.params.push_back(TerrainParameter("terrainTiles", OpParamType::Data,
        "Array of GUIDs when analyzing multiple Terrains. Up to 16", OpData{}));
    drainage.exec = [](OpContext& context, const OpArgs& args) {
        auto* world = context.ctx.activeScene;
        if (!world) {
            return OpResult::Err("NO_TERRAIN", "Specify a valid Terrain.");
        }
        const auto* owner = ResolveTerrainNode(context, args.GetString("node"));
        std::vector<TerrainAnalysisSurface> surfaces;
        if (!ResolveTerrainAnalysisSurfaces(*world, owner, args.GetData("terrainTiles"), surfaces)) {
            return OpResult::Err("NO_TERRAIN", "Specify a valid Terrain.");
        }
        const int maxEdges = args.GetInt("maxEdges", 512);
        const float minArea = args.GetFloat("minArea", 16.0f);
        if (maxEdges < 0 || maxEdges > 2048 || !std::isfinite(minArea) || minArea < 0) {
            return OpResult::Err("BAD_ARG", "maxEdges must be 0-2048 and minArea must be a finite non-negative value.");
        }
        scene::FlushWorldTransforms(*world);
        TerrainShoreSettings settings;
        settings.seed = args.GetVec3("seed");
        settings.width = args.GetFloat("width", settings.width);
        settings.depth = args.GetFloat("depth", settings.depth);
        settings.spacing = args.GetFloat("spacing", settings.spacing);
        TerrainDrainage graph;
        std::string diagnostic;
        if (!BuildTerrainDrainage(surfaces, settings, graph, diagnostic, minArea)) {
            return OpResult::Err("DRAINAGE_NOT_FOUND", diagnostic);
        }
        const auto describe = [&](int index) {
            const auto& node = graph.nodes[index];
            const auto size = DrainageRiverSize(node, graph.step);
            auto data = OpData::MakeObject();
            data.Set("index", index);
            data.Set("ground", node.ground);
            data.Set("waterHeight", node.waterHeight);
            data.Set("riverSurfaceHeight", node.riverHeight);
            data.Set("area", node.area);
            data.Set("downstream", node.downstream);
            data.Set("width", size.x);
            data.Set("depth", size.y);
            return data;
        };
        auto data = OpData::MakeObject();
        data.Set("tileCount", static_cast<int>(surfaces.size()));
        data.Set("seed", describe(graph.seed));
        data.Set("spill", describe(graph.spill));
        data.Set("outlet", describe(graph.outlet));
        auto edges = OpData::MakeArray();
        int total = 0;
        for (std::size_t i = 0; i < graph.nodes.size(); ++i) {
            const auto& node = graph.nodes[i];
            if (node.downstream < 0 || node.area < minArea) {
                continue;
            }
            if (total++ >= maxEdges) {
                continue;
            }
            auto edge = describe(static_cast<int>(i));
            edge.Set("destination", graph.nodes[node.downstream].ground);
            edges.Push(std::move(edge));
        }
        data.Set("edgeCount", total);
        data.Set("truncated", total > maxEdges);
        data.Set("edges", std::move(edges));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(drainage));
}

} // namespace terrain_ops

} // namespace fbzz::editor
