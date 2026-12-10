/// @file    WorldHandlers.cpp
/// @brief   terrain.* / navmesh.* / environment / audio / ui のハンドラー。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "Op/Scene/ComponentReflection.hpp"
#include "OperatorBacked.hpp"
#include "PayloadArgs.hpp"
#include "Op/Effects/AudioControlOperatorsInternal.hpp"
#include "Op/World/TerrainBrushOperatorsInternal.hpp"

#include <Editor/Ai/Serialization/JsonReflector.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Tools/TerrainBrush.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Application.hpp>
#include <Engine/Scene/Components/ComponentRegistry.hpp>
#include <Engine/Scene/Components/Audio/AudioListenerComponent.hpp>
#include <Engine/Scene/Components/Audio/AudioSourceComponent.hpp>
#include <Engine/Scene/Components/Lighting/LightComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshBakeSystem.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshQuery.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Engine/Audio/AudioManager.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @name Terrain

/// @brief heightData / スプラット / 穴の統計を返す。
/// @note 値そのもの (65x65 で 4225 個) は返さず起伏の要約のみ。実値は terrain.sample で読む。
/// @see Docs/design/terrain-layers.md
JsonValue TerrainStatsJson(const scene::TerrainComponent& terrain)
{
    JsonValue stats = JsonValue::MakeObject();
    const size_t expected = static_cast<size_t>(terrain.columns) * static_cast<size_t>(terrain.rows);
    const bool hasHeight = terrain.heightData.size() == expected && expected > 0;
    stats.Set("hasHeightData", JsonValue(hasHeight));
    if (hasHeight) {
        float minValue = terrain.heightData[0];
        float maxValue = terrain.heightData[0];
        double sum = 0.0;
        for (float value : terrain.heightData) {
            minValue = std::min(minValue, value);
            maxValue = std::max(maxValue, value);
            sum += static_cast<double>(value);
        }
        // 正規化値でなくワールド高さで返す。AI が指定する targetHeight と単位を揃えるため。
        stats.Set("minHeight", JsonValue(minValue * terrain.maxHeight));
        stats.Set("maxHeight", JsonValue(maxValue * terrain.maxHeight));
        stats.Set("meanHeight", JsonValue(sum / static_cast<double>(expected) * terrain.maxHeight));
        stats.Set("flat", JsonValue((maxValue - minValue) * terrain.maxHeight < 0.001f));
    }
    const bool hasSplat = terrain.HasValidSplat() && expected > 0;
    stats.Set("hasSplatData", JsonValue(hasSplat));
    if (hasSplat) {
        // 層ごとの «重みの総和 / 頂点数»。4 枠に入らない層は 0 になる。
        std::vector<double> layerSum(static_cast<size_t>(terrain.LayerCount()), 0.0);
        const size_t slots = static_cast<size_t>(scene::TERRAIN_SPLAT_SLOTS);
        for (size_t i = 0; i < expected * slots; ++i) {
            const size_t layer = terrain.splatIndices[i];
            if (terrain.splatWeights[i] != 0 && layer < layerSum.size()) {
                layerSum[layer] += static_cast<double>(terrain.splatWeights[i]);
            }
        }
        JsonValue coverage = JsonValue::MakeArray();
        for (double sum : layerSum) {
            coverage.Push(JsonValue(sum / (static_cast<double>(expected) * 255.0)));
        }
        stats.Set("layerCoverage", std::move(coverage));
    }
    return stats;
}

OpResult DoTerrainInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const std::string filterId = StringField(payload, "id");

    JsonValue terrains = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::TerrainComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        auto* terrain = activeScene->GetComponent<scene::TerrainComponent>(eid);
        if (go == nullptr || terrain == nullptr) {
            continue;
        }
        if (!filterId.empty() && go->instanceId != filterId) {
            continue;
        }

        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("enabled", JsonValue(terrain->enabled));
        entry.Set("columns", JsonValue(terrain->columns));
        entry.Set("rows", JsonValue(terrain->rows));
        entry.Set("cellSize", JsonValue(terrain->cellSize));
        entry.Set("maxHeight", JsonValue(terrain->maxHeight));
        entry.Set("chunkSize", JsonValue(terrain->chunkSize));
        entry.Set("terrainAssetPath", JsonValue(terrain->terrainAssetPath));
        // ローカル寸法とワールド原点。ブラシ位置をワールドで指定するために両方要る。
        entry.Set("localSize", VectorToJson({
            static_cast<float>(terrain->columns - 1) * terrain->cellSize,
            terrain->maxHeight,
            static_cast<float>(terrain->rows - 1) * terrain->cellSize }));
        entry.Set("worldOrigin", VectorToJson(go->transform.worldPosition));
        entry.Set("heightBlendDepth", JsonValue(terrain->heightBlendDepth));
        entry.Set("layerCount", JsonValue(terrain->LayerCount()));
        entry.Set("holeCount", JsonValue(static_cast<int>(terrain->CountHoles())));
        JsonValue layers = JsonValue::MakeArray();
        for (int i = 0; i < terrain->LayerCount(); ++i) {
            JsonValue layer = JsonValue::MakeObject();
            layer.Set("index", JsonValue(i));
            layer.Set("material", JsonValue(terrain->layerMaterials[static_cast<size_t>(i)]));
            layers.Push(std::move(layer));
        }
        entry.Set("layers", std::move(layers));
        entry.Set("stats", TerrainStatsJson(*terrain));
        terrains.Push(std::move(entry));
    }

    if (!filterId.empty() && terrains.AsArray().empty()) {
        return OpResult::Err("NOT_PRESENT", "No node with a TerrainComponent was found: " + filterId);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("count", JsonValue(static_cast<int>(terrains.AsArray().size())));
    result.Set("terrains", std::move(terrains));
    return OkJson(std::move(result));
}

/// @brief 指定ワールド点の高さ・法線・レイヤー重みを返す。
/// @note オブジェクトを置く前の下見や、sculpt 後の平坦確認に使う。
OpResult DoTerrainSample(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const JsonValue* points = payload.Find("points");
    if (points == nullptr || !points->IsArray() || points->AsArray().empty()) {
        return OpResult::Err("BAD_ARG", "points ([[x,y,z], ...]) is required.");
    }
    if (points->AsArray().size() > 256) {
        return OpResult::Err("BAD_ARG", "points accepts at most 256 points.");
    }
    const std::string restrictTo = StringField(payload, "id");

    JsonValue samples = JsonValue::MakeArray();
    for (const JsonValue& pointValue : points->AsArray()) {
        if (!pointValue.IsArray() || pointValue.AsArray().size() < 2) {
            continue;
        }
        const auto& array = pointValue.AsArray();
        // [x, z] の 2 要素も許す (高さを問い合わせるのに y は不要なため)。
        const bool hasY = array.size() >= 3;
        const math::Vector3 world{
            static_cast<float>(array[0].AsNumber()),
            hasY ? static_cast<float>(array[1].AsNumber()) : 0.0f,
            static_cast<float>(array[hasY ? 2 : 1].AsNumber())
        };
        JsonValue sample = JsonValue::MakeObject();
        sample.Set("query", VectorToJson(world));
        const std::vector<TerrainHit> hits = CollectTerrainsUnderBrush(*activeScene, world, 0.0f, restrictTo);
        if (hits.empty()) {
            sample.Set("onTerrain", JsonValue(false));
            samples.Push(std::move(sample));
            continue;
        }
        const TerrainHit& hit = hits.front();
        const scene::TerrainComponent& terrain = *hit.terrain;
        const float localHeight = terrain.GetHeightAt(hit.local.x, hit.local.z);
        const math::Vector3 localNormal = terrain.GetNormalAt(hit.local.x, hit.local.z);
        sample.Set("onTerrain", JsonValue(true));
        sample.Set("terrainId", JsonValue(hit.go->instanceId));
        sample.Set("local", VectorToJson({ hit.local.x, localHeight, hit.local.z }));
        // 高さはワールド Y で返す (ブラシの targetHeight もワールド系で受けるため)。
        sample.Set("worldHeight", JsonValue(ToTerrainWorld(hit.go->transform,
            { hit.local.x, localHeight, hit.local.z }).y));
        sample.Set("normal", VectorToJson(localNormal));
        // 斜度は NavMesh の歩行可否と直結するので、法線から算出して添える。
        sample.Set("slopeDegrees", JsonValue(math::ToDeg(std::acos(
            std::clamp(localNormal.y, -1.0f, 1.0f)))));
        sample.Set("hole", JsonValue(terrain.IsHoleAtLocal(hit.local.x, hit.local.z)));
        if (terrain.HasValidSplat() && terrain.cellSize > 0.0f) {
            // 最寄り頂点の 4 枠のうち重みを持つ層だけを返す。正準形なので重みの降順に並ぶ。
            const int gx = std::clamp(static_cast<int>(hit.local.x / terrain.cellSize + 0.5f), 0, terrain.columns - 1);
            const int gz = std::clamp(static_cast<int>(hit.local.z / terrain.cellSize + 0.5f), 0, terrain.rows - 1);
            const size_t base = (static_cast<size_t>(gz) * static_cast<size_t>(terrain.columns)
                               + static_cast<size_t>(gx)) * static_cast<size_t>(scene::TERRAIN_SPLAT_SLOTS);
            JsonValue weights = JsonValue::MakeArray();
            for (size_t slot = 0; slot < static_cast<size_t>(scene::TERRAIN_SPLAT_SLOTS); ++slot) {
                const std::uint8_t weight = terrain.splatWeights[base + slot];
                if (weight == 0) {
                    continue;
                }
                JsonValue layerWeight = JsonValue::MakeObject();
                layerWeight.Set("layer", JsonValue(static_cast<int>(terrain.splatIndices[base + slot])));
                layerWeight.Set("weight", JsonValue(static_cast<float>(weight) / 255.0f));
                weights.Push(std::move(layerWeight));
            }
            sample.Set("layerWeights", std::move(weights));
        }
        samples.Push(std::move(sample));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("count", JsonValue(static_cast<int>(samples.AsArray().size())));
    result.Set("samples", std::move(samples));
    return OkJson(std::move(result));
}

/// @name NavMesh

/// @brief Surface の設定・ベイク結果・XZ バウンドを返す。
JsonValue NavMeshSurfaceJson(GameObject& go, const scene::NavMeshSurfaceComponent& surface)
{
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("id", JsonValue(go.instanceId));
    entry.Set("name", JsonValue(go.name));
    entry.Set("enabled", JsonValue(surface.enabled));
    entry.Set("agentTypeId", JsonValue(surface.agentTypeId));
    entry.Set("collectObjects", JsonValue(
        surface.collectObjects == scene::NavMeshCollectObjects::Volume ? "volume" : "thisObject"));
    entry.Set("size", VectorToJson(surface.size));
    entry.Set("cellSize", JsonValue(surface.cellSize));
    entry.Set("maxSlopeAngleDeg", JsonValue(surface.maxSlopeAngleDeg));
    entry.Set("agentRadius", JsonValue(surface.agentRadius));
    entry.Set("agentHeight", JsonValue(surface.agentHeight));
    entry.Set("maxClimb", JsonValue(surface.maxClimb));
    const char* stateName = "idle";
    if (surface.bakeState == scene::NavMeshBakeState::Baking) {
        stateName = "baking";
    } else if (surface.bakeState == scene::NavMeshBakeState::Done) {
        stateName = "done";
    }
    entry.Set("bakeState", JsonValue(stateName));
    entry.Set("bakeProgress", JsonValue(surface.bakeProgress));
    entry.Set("needsBake", JsonValue(surface.needsBake));
    entry.Set("polygonCount", JsonValue(static_cast<int>(surface.navMesh.Polygons().size())));
    entry.Set("offMeshLinkCount", JsonValue(static_cast<int>(surface.navMesh.OffMeshLinks().size())));
    // polygonCount=0 だけでは傾斜・障害物・エージェント半径のどれで落ちたか分からないため、内訳を添える。
    if (!surface.bakeStats.failReason.empty()) {
        entry.Set("failReason", JsonValue(surface.bakeStats.failReason));
    }
    if (surface.bakeStats.cellsX > 0) {
        JsonValue bakeInfo = JsonValue::MakeObject();
        bakeInfo.Set("seconds",     JsonValue(surface.bakeStats.bakeSeconds));
        bakeInfo.Set("cellsX",      JsonValue(surface.bakeStats.cellsX));
        bakeInfo.Set("cellsZ",      JsonValue(surface.bakeStats.cellsZ));
        bakeInfo.Set("walkable",    JsonValue(surface.bakeStats.walkableCells));
        bakeInfo.Set("tooSteep",    JsonValue(surface.bakeStats.steepCells));
        bakeInfo.Set("tooHighStep", JsonValue(surface.bakeStats.stepCells));
        bakeInfo.Set("obstructed",  JsonValue(surface.bakeStats.obstructedCells));
        bakeInfo.Set("eroded",      JsonValue(surface.bakeStats.erodedCells));
        bakeInfo.Set("areaSquareMeters", JsonValue(surface.bakeStats.areaSquareMeters));
        entry.Set("bake", std::move(bakeInfo));
    }
    // 歩ける範囲そのもの。AI が目的地を選ぶ唯一の手掛かりになる。
    if (!surface.navMesh.Polygons().empty()) {
        math::Vector3 boundsMin{ 1e30f, 1e30f, 1e30f };
        math::Vector3 boundsMax{ -1e30f, -1e30f, -1e30f };
        std::unordered_map<int, int> areaHistogram;
        for (const scene::NavMeshPolygon& polygon : surface.navMesh.Polygons()) {
            ++areaHistogram[polygon.areaType];
            for (const math::Vector3& vertex : polygon.vertices) {
                boundsMin = { std::min(boundsMin.x, vertex.x), std::min(boundsMin.y, vertex.y), std::min(boundsMin.z, vertex.z) };
                boundsMax = { std::max(boundsMax.x, vertex.x), std::max(boundsMax.y, vertex.y), std::max(boundsMax.z, vertex.z) };
            }
        }
        JsonValue bounds = JsonValue::MakeObject();
        bounds.Set("min", VectorToJson(boundsMin));
        bounds.Set("max", VectorToJson(boundsMax));
        entry.Set("bounds", std::move(bounds));
        JsonValue areas = JsonValue::MakeArray();
        for (const auto& [areaType, count] : areaHistogram) {
            JsonValue area = JsonValue::MakeObject();
            area.Set("areaType", JsonValue(areaType));
            area.Set("polygons", JsonValue(count));
            area.Set("cost", JsonValue(surface.areaCosts[static_cast<size_t>(std::clamp(areaType, 0, 31))]));
            areas.Push(std::move(area));
        }
        entry.Set("areas", std::move(areas));
    }
    return entry;
}

OpResult DoNavMeshState(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const std::string filterId = StringField(payload, "id");

    JsonValue surfaces = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::NavMeshSurfaceComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        auto* surface = activeScene->GetComponent<scene::NavMeshSurfaceComponent>(eid);
        if (go == nullptr || surface == nullptr) {
            continue;
        }
        if (!filterId.empty() && go->instanceId != filterId) {
            continue;
        }
        JsonValue entry = NavMeshSurfaceJson(*go, *surface);
        // 古い NavMesh でも navmesh_find_path は成功を返すため、地形変更後の不整合を stale で明示する。
        if (surface->navMesh.IsValid()) {
            const uint64_t current = scene::HashNavMeshBakeSources(*activeScene, eid);
            entry.Set("stale", JsonValue(current != surface->bakedSourceHash));
        }
        surfaces.Push(std::move(entry));
    }

    // Agent 側も併せて返す。「経路が引けない」の原因が Surface 側か Agent 設定側かは、両方を並べて初めて切り分けられる (agentTypeId の食い違いが典型)。
    JsonValue agents = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::NavMeshAgentComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        auto* agent = activeScene->GetComponent<scene::NavMeshAgentComponent>(eid);
        if (go == nullptr || agent == nullptr) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("enabled", JsonValue(agent->enabled));
        entry.Set("agentTypeId", JsonValue(agent->agentTypeId));
        entry.Set("areaMask", JsonValue(agent->areaMask));
        entry.Set("position", VectorToJson(go->transform.worldPosition));
        entry.Set("hasDestination", JsonValue(agent->hasDestination));
        if (agent->hasDestination) {
            entry.Set("destination", VectorToJson(agent->destination));
        }
        const char* agentState = "idle";
        if (agent->state == scene::NavMeshAgentState::MOVING) {
            agentState = "moving";
        } else if (agent->state == scene::NavMeshAgentState::TRAVERSING_LINK) {
            agentState = "traversingLink";
        }
        entry.Set("state", JsonValue(agentState));
        entry.Set("pathWaypoints", JsonValue(static_cast<int>(agent->path.size())));
        entry.Set("currentWaypoint", JsonValue(static_cast<int>(agent->currentWaypoint)));
        entry.Set("isStopped", JsonValue(agent->isStopped));
        entry.Set("destinationReached", JsonValue(agent->destinationReached));
        entry.Set("currentSpeed", JsonValue(agent->currentSpeed));
        agents.Push(std::move(entry));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("surfaceCount", JsonValue(static_cast<int>(surfaces.AsArray().size())));
    result.Set("surfaces", std::move(surfaces));
    result.Set("agentCount", JsonValue(static_cast<int>(agents.AsArray().size())));
    result.Set("agents", std::move(agents));
    return OkJson(std::move(result));
}

/// @brief agentTypeId に一致し、ベイク済みの Surface を選ぶ。id 指定があればそれを優先する。
scene::NavMeshSurfaceComponent* ResolveNavMeshSurface(scene::Scene& activeScene,
                                                      const std::string& nodeId,
                                                      int agentTypeId,
                                                      GameObject** outGo)
{
    for (scene::EntityID eid : activeScene.GetEntities<scene::NavMeshSurfaceComponent>()) {
        GameObject* go = activeScene.GetGameObject(eid);
        auto* surface = activeScene.GetComponent<scene::NavMeshSurfaceComponent>(eid);
        if (go == nullptr || surface == nullptr) {
            continue;
        }
        if (!nodeId.empty()) {
            if (go->instanceId != nodeId) {
                continue;
            }
        } else {
            if (!surface->enabled || surface->agentTypeId != agentTypeId) {
                continue;
            }
            if (!surface->navMesh.IsValid()) {
                continue;
            }
        }
        if (outGo != nullptr) {
            *outGo = go;
        }
        return surface;
    }
    return nullptr;
}

/// @brief 2 点間の経路を、Agent が実際に使うのと同じ A* + Funnel で引く。
/// @note 「敵がここへ来ない」の原因は BT の条件・Agent 設定・NavMesh の穴の 3 通りで、3 つ目は経路を引くまで分からない。
OpResult DoNavMeshPath(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }

    math::Vector3 from;
    math::Vector3 to;
    // from は座標でも Agent の NodeId でも指定できる (「今いる場所から」が最も多い問い合わせ)。
    const std::string fromNodeId = StringField(payload, "fromId");
    int agentTypeId = 0;
    int areaMask = -1;
    if (const JsonValue* v = payload.Find("agentTypeId"); v != nullptr && v->IsNumber()) {
        agentTypeId = v->AsInt();
    }
    if (const JsonValue* v = payload.Find("areaMask"); v != nullptr && v->IsNumber()) {
        areaMask = v->AsInt();
    }
    if (!fromNodeId.empty()) {
        GameObject* fromGo = activeScene->FindByGuid(fromNodeId);
        if (fromGo == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "fromId not found: " + fromNodeId);
        }
        from = fromGo->transform.worldPosition;
        // Agent があればその agentTypeId / areaMask を既定として引き継ぐ。
        if (auto* agent = fromGo->GetComponent<scene::NavMeshAgentComponent>()) {
            if (payload.Find("agentTypeId") == nullptr) {
                agentTypeId = agent->agentTypeId;
            }
            if (payload.Find("areaMask") == nullptr) {
                areaMask = agent->areaMask;
            }
        }
    } else if (!ReadVec3(payload, "from", from)) {
        return OpResult::Err("BAD_ARG", "from ([x,y,z]) or fromId is required.");
    }
    const std::string toNodeId = StringField(payload, "toId");
    if (!toNodeId.empty()) {
        GameObject* toGo = activeScene->FindByGuid(toNodeId);
        if (toGo == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "toId not found: " + toNodeId);
        }
        to = toGo->transform.worldPosition;
    } else if (!ReadVec3(payload, "to", to)) {
        return OpResult::Err("BAD_ARG", "to ([x,y,z]) or toId is required.");
    }

    GameObject* surfaceGo = nullptr;
    scene::NavMeshSurfaceComponent* surface =
        ResolveNavMeshSurface(*activeScene, StringField(payload, "surfaceId"), agentTypeId, &surfaceGo);
    if (surface == nullptr) {
        return OpResult::Err("NO_NAVMESH",
            "agentTypeId=" + std::to_string(agentTypeId) + " has no baked NavMesh Surface.");
    }
    if (!surface->navMesh.IsValid()) {
        return OpResult::Err("NAVMESH_NOT_BAKED", "The NavMesh is not baked. Run navmesh_bake.");
    }

    const scene::NavMesh& navMesh = surface->navMesh;
    const int startPoly = scene::FindNearestPolygon(navMesh, from);
    const int goalPoly  = scene::FindNearestPolygon(navMesh, to);

    JsonValue result = JsonValue::MakeObject();
    result.Set("surfaceId", JsonValue(surfaceGo != nullptr ? surfaceGo->instanceId : std::string{}));
    result.Set("agentTypeId", JsonValue(agentTypeId));
    result.Set("areaMask", JsonValue(areaMask));
    result.Set("from", VectorToJson(from));
    result.Set("to", VectorToJson(to));
    result.Set("startPolygon", JsonValue(startPoly));
    result.Set("goalPolygon", JsonValue(goalPoly));

    if (startPoly < 0 || goalPoly < 0) {
        result.Set("found", JsonValue(false));
        result.Set("reason", JsonValue("START_OR_GOAL_OFF_NAVMESH"));
        return OkJson(std::move(result));
    }

    std::vector<int> polyPath;
    if (!scene::FindPolygonPath(navMesh, startPoly, goalPoly, polyPath, {areaMask, surface->areaCosts, agentTypeId})) {
        result.Set("found", JsonValue(false));
        // 到達不能とエリアマスクによる遮断は A* からは区別できない。areaMask を返すので -1 で引き直せば切り分けられる。
        result.Set("reason", JsonValue("NO_PATH"));
        return OkJson(std::move(result));
    }

    const std::vector<math::Vector3> corners = scene::BuildFunnelPath(navMesh, polyPath, from, to);
    JsonValue cornerArray = JsonValue::MakeArray();
    float length = 0.0f;
    for (size_t i = 0; i < corners.size(); ++i) {
        cornerArray.Push(VectorToJson(corners[i]));
        if (i > 0) {
            length += (corners[i] - corners[i - 1]).Length();
        }
    }
    result.Set("found", JsonValue(true));
    result.Set("corners", std::move(cornerArray));
    result.Set("cornerCount", JsonValue(static_cast<int>(corners.size())));
    result.Set("polygonCount", JsonValue(static_cast<int>(polyPath.size())));
    result.Set("length", JsonValue(length));
    // 直線距離との比。大きいほど遠回り = 障害物か穴を迂回している。
    const float straight = (to - from).Length();
    result.Set("straightDistance", JsonValue(straight));
    result.Set("detourRatio", JsonValue(straight > 0.0001f ? length / straight : 1.0f));
    return OkJson(std::move(result));
}

/// @brief 指定点が NavMesh 上か、面上ならその高さを返す。Agent の湧き位置を決めるのに使う。
OpResult DoNavMeshSample(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const JsonValue* points = payload.Find("points");
    if (points == nullptr || !points->IsArray() || points->AsArray().empty()) {
        return OpResult::Err("BAD_ARG", "points ([[x,y,z], ...]) is required.");
    }
    if (points->AsArray().size() > 256) {
        return OpResult::Err("BAD_ARG", "points accepts at most 256 points.");
    }

    int agentTypeId = 0;
    if (const JsonValue* v = payload.Find("agentTypeId"); v != nullptr && v->IsNumber()) {
        agentTypeId = v->AsInt();
    }
    GameObject* surfaceGo = nullptr;
    scene::NavMeshSurfaceComponent* surface =
        ResolveNavMeshSurface(*activeScene, StringField(payload, "surfaceId"), agentTypeId, &surfaceGo);
    if (surface == nullptr || !surface->navMesh.IsValid()) {
        return OpResult::Err("NO_NAVMESH", "There is no baked NavMesh Surface.");
    }

    JsonValue samples = JsonValue::MakeArray();
    for (const JsonValue& pointValue : points->AsArray()) {
        if (!pointValue.IsArray() || pointValue.AsArray().size() < 3) {
            continue;
        }
        const auto& array = pointValue.AsArray();
        const math::Vector3 query{
            static_cast<float>(array[0].AsNumber()),
            static_cast<float>(array[1].AsNumber()),
            static_cast<float>(array[2].AsNumber())
        };
        JsonValue sample = JsonValue::MakeObject();
        sample.Set("query", VectorToJson(query));
        const int polygon = scene::FindNearestPolygon(surface->navMesh, query);
        if (polygon < 0) {
            sample.Set("onNavMesh", JsonValue(false));
            samples.Push(std::move(sample));
            continue;
        }
        const bool inside = surface->navMesh.Polygons()[static_cast<size_t>(polygon)].ContainsXZ(query.x, query.z);
        const float height = scene::SampleNavMeshHeight(surface->navMesh, query);
        sample.Set("onNavMesh", JsonValue(inside));
        sample.Set("polygon", JsonValue(polygon));
        sample.Set("areaType", JsonValue(surface->navMesh.Polygons()[static_cast<size_t>(polygon)].areaType));
        // 面の外なら最近傍ポリゴンへ寄せた点を返す。Agent を置き直す座標としてそのまま使える。
        sample.Set("nearest", VectorToJson({ query.x, height <= -1e6f ? query.y : height, query.z }));
        if (!inside) {
            sample.Set("distanceXZ", JsonValue(std::sqrt(
                surface->navMesh.Polygons()[static_cast<size_t>(polygon)].DistanceSqXZ(query.x, query.z))));
        }
        samples.Push(std::move(sample));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("surfaceId", JsonValue(surfaceGo != nullptr ? surfaceGo->instanceId : std::string{}));
    result.Set("count", JsonValue(static_cast<int>(samples.AsArray().size())));
    result.Set("samples", std::move(samples));
    return OkJson(std::move(result));
}

/// @name Environment (空・光・霧・ポストプロセス)

/// @brief 環境系コンポーネントの一覧。Reflect 済みの値を editor_catalog のフィールド定義と 1 対 1 で返す。
/// @note 空・太陽・霧・IBL・雲・ポストは別々の GameObject に散らばっており、明るさの理由を 1 回で読めるようにする。
OpResult DoEnvironmentInspect(editor::EditorContext& ctx)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }

    // 対象は ComponentCategory::Environment 登録型すべて。名前表を書くと新規コンポーネントが AI から見えなくなる。
    std::unordered_set<std::string> environmentTypes;
    scene::ForEachRegisteredComponent([&]<typename T, typename Reg>() {
        if constexpr (Reg::category == scene::ComponentCategory::Environment
                   && Reg::inspectorMode != scene::ComponentInspectorMode::Hidden) {
            environmentTypes.insert(Reg::serializedName);
        }
    });

    JsonValue nodes = JsonValue::MakeArray();
    for (GameObject& gameObject : activeScene->GameObjects()) {
        GameObject* go = &gameObject;
        JsonValue components = component_reflection::Snapshot(*go);
        JsonValue matched = JsonValue::MakeArray();
        for (const JsonValue& component : components.AsArray()) {
            const JsonValue* typeValue = component.Find("type");
            if (typeValue == nullptr || !typeValue->IsString()) {
                continue;
            }
            if (environmentTypes.contains(typeValue->AsString())) {
                matched.Push(component);
            }
        }
        if (matched.AsArray().empty()) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("active", JsonValue(go->activeSelf()));
        entry.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
        entry.Set("components", std::move(matched));
        nodes.Push(std::move(entry));
    }

    // ライトは環境の一部だが数が多いので、種別と強度だけの要約にする。
    JsonValue lights = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::LightComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        auto* light = activeScene->GetComponent<scene::LightComponent>(eid);
        if (go == nullptr || light == nullptr) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("active", JsonValue(go->activeSelf()));
        entry.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
        entry.Set("position", VectorToJson(go->transform.worldPosition));
        entry.Set("forward", VectorToJson(go->transform.Forward()));
        JsonReadReflector reader(true);
        light->Reflect(reader);
        entry.Set("fields", reader.Result());
        lights.Push(std::move(entry));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("nodeCount", JsonValue(static_cast<int>(nodes.AsArray().size())));
    result.Set("nodes", std::move(nodes));
    result.Set("lightCount", JsonValue(static_cast<int>(lights.AsArray().size())));
    result.Set("lights", std::move(lights));
    return OkJson(std::move(result));
}

/// @name Audio

OpResult DoAudioInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const std::string filterId = StringField(payload, "id");

    JsonValue sources = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::AudioSourceComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        auto* source = activeScene->GetComponent<scene::AudioSourceComponent>(eid);
        if (go == nullptr || source == nullptr) {
            continue;
        }
        if (!filterId.empty() && go->instanceId != filterId) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("active", JsonValue(go->activeSelf()));
        entry.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
        entry.Set("position", VectorToJson(go->transform.worldPosition));
        JsonReadReflector reader(true);
        source->Reflect(reader);
        entry.Set("fields", reader.Result());
        // 再生状態は保存対象でなく Reflect に載らないため、runtime として明示的に足す。
        JsonValue runtime = JsonValue::MakeObject();
        runtime.Set("playing", JsonValue(source->m_isPlaying));
        runtime.Set("paused", JsonValue(source->m_isPaused));
        runtime.Set("voiceId", JsonValue(static_cast<int>(source->m_voiceId)));
        runtime.Set("playOnAwakeFired", JsonValue(source->m_played));
        entry.Set("runtime", std::move(runtime));
        sources.Push(std::move(entry));
    }

    JsonValue listeners = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::AudioListenerComponent>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        if (go == nullptr) {
            continue;
        }
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("id", JsonValue(go->instanceId));
        entry.Set("name", JsonValue(go->name));
        entry.Set("active", JsonValue(go->activeSelf()));
        entry.Set("activeInHierarchy", JsonValue(go->activeInHierarchy()));
        entry.Set("position", VectorToJson(go->transform.worldPosition));
        listeners.Push(std::move(entry));
    }

    // AudioSource の busName が指せる名前の一覧。未知の名前はエラーにならず Master へ落ちるだけになる。
    JsonValue buses = JsonValue::MakeArray();
    int voiceLimit   = 0;
    int activeVoices = 0;
    if (auto* audioManager = core::Application::Get().GetAudioManager()) {
        voiceLimit   = static_cast<int>(audioManager->VoiceLimit());
        activeVoices = static_cast<int>(audioManager->ActiveVoiceCount());
        for (const audio::BusDesc& desc : audioManager->BusLayout()) {
            JsonValue entry = JsonValue::MakeObject();
            entry.Set("name", JsonValue(desc.name));
            entry.Set("parent", JsonValue(desc.parent));
            entry.Set("volume", JsonValue(desc.volume));
            entry.Set("lowPassCutoff", JsonValue(desc.lowPassCutoff));
            // AudioReverbZone が効くのは reverb=true のバスへ出している音だけ。
            entry.Set("reverb", JsonValue(desc.reverb));
            buses.Push(std::move(entry));
        }
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("sourceCount", JsonValue(static_cast<int>(sources.AsArray().size())));
    result.Set("sources", std::move(sources));
    result.Set("listenerCount", JsonValue(static_cast<int>(listeners.AsArray().size())));
    result.Set("listeners", std::move(listeners));
    result.Set("buses", std::move(buses));
    // 同時発音の上限に張り付いていると、優先度の低い音から畳まれて鳴らなくなる。
    result.Set("voiceLimit", JsonValue(voiceLimit));
    result.Set("activeVoices", JsonValue(activeVoices));
    // 3D 減衰は Listener が無いと成立しない。「音が聞こえない」の最頻出原因なので明示する。
    if (listeners.AsArray().empty()) {
        result.Set("warning", JsonValue("There is no AudioListener in the scene (distance attenuation of 3D sound has no effect)."));
    }
    return OkJson(std::move(result));
}

/// @name UI

/// @brief Canvas を根とする UI ツリーを、矩形と描画順が読める形で返す。
/// @note scene_get_tree の階層だけでは画面のどこに何が出るか分からず、viewport_capture の絵と突き合わせられない。
JsonValue UIElementJson(GameObject& go)
{
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("id", JsonValue(go.instanceId));
    entry.Set("name", JsonValue(go.name));
    entry.Set("active", JsonValue(go.activeSelf()));
    entry.Set("activeInHierarchy", JsonValue(go.activeInHierarchy()));
    entry.Set("components", component_reflection::Snapshot(go));
    JsonValue children = JsonValue::MakeArray();
    for (int i = 0; i < go.GetChildCount(); ++i) {
        GameObject* child = go.GetChild(i);
        if (child == nullptr || child->IsRuntimeGenerated()) {
            continue;
        }
        children.Push(UIElementJson(*child));
    }
    entry.Set("children", std::move(children));
    return entry;
}

OpResult DoUIInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "No active scene.");
    }
    const std::string filterId = StringField(payload, "id");

    JsonValue canvases = JsonValue::MakeArray();
    for (scene::EntityID eid : activeScene->GetEntities<scene::UICanvas>()) {
        GameObject* go = activeScene->GetGameObject(eid);
        if (go == nullptr) {
            continue;
        }
        if (!filterId.empty() && go->instanceId != filterId) {
            continue;
        }
        canvases.Push(UIElementJson(*go));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("count", JsonValue(static_cast<int>(canvases.AsArray().size())));
    result.Set("canvases", std::move(canvases));
    // 編集対象として選ばれている Canvas。UIViewport の操作対象と AI の対象を一致させる。
    if (ctx.activeUICanvas.IsValid()) {
        if (GameObject* activeCanvas = activeScene->GetGameObject(ctx.activeUICanvas)) {
            result.Set("activeCanvasId", JsonValue(activeCanvas->instanceId));
        }
    }
    // UI は Game View の解像度で座標が決まるので、基準の画面サイズも返す。
    JsonValue viewport = JsonValue::MakeObject();
    viewport.Set("width", JsonValue(ctx.gameViewportWidth));
    viewport.Set("height", JsonValue(ctx.gameViewportHeight));
    result.Set("gameViewport", std::move(viewport));
    return OkJson(std::move(result));
}

/// @name Operator へ委ねる型
/// @note 編集の実体 (検証・command の組み立て) は Operator にある。ここは payload の値を引数へ写す対応だけを持つ。

/// @brief terrain.sculpt / terrain.paint の payload を引数へ写す。op 固有の値は使わない側の Operator が無視する。
bool ReadTerrainStrokeArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                                const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "id", args, "node");
    CopyVec3(payload, "position", args, "position");
    CopyFloat(payload, "radius", args, "radius");
    CopyFloat(payload, "strength", args, "strength");
    CopyString(payload, "falloff", args, "falloff");
    CopyInt(payload, "iterations", args, "iterations");
    CopyString(payload, "op", args, "operation");
    CopyFloat(payload, "targetHeight", args, "targetHeight");
    CopyFloat(payload, "noiseScale", args, "noiseScale");
    CopyFloat(payload, "noiseOctaves", args, "noiseOctaves");
    // seed は 32 bit 全域を正確に運ぶため float にせず倍精度の値のまま渡す。
    if (const JsonValue* seed = payload.Find("seed"); seed != nullptr && seed->IsNumber()) {
        args.Set("seed", OpData(seed->AsNumber()));
    }
    CopyFloat(payload, "terraceStep", args, "terraceStep");
    CopyFloat(payload, "terraceSharpness", args, "terraceSharpness");
    CopyFloat(payload, "talus", args, "talus");
    CopyFloat(payload, "droplets", args, "droplets");
    CopyInt(payload, "layer", args, "layer");
    return true;
}

bool ReadTerrainRampArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                              const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "id", args, "node");
    CopyVec3(payload, "start", args, "start");
    CopyVec3(payload, "end", args, "end");
    CopyFloat(payload, "radius", args, "radius");
    CopyFloat(payload, "strength", args, "strength");
    CopyString(payload, "falloff", args, "falloff");
    return true;
}

bool ReadTerrainHoleArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                              const JsonValue& payload, OpArgs& args, OpResult& err)
{
    CopyString(payload, "id", args, "node");
    CopyVec3(payload, "position", args, "position");
    CopyFloat(payload, "radius", args, "radius");
    if (const JsonValue* erase = payload.Find("erase"); erase != nullptr) {
        if (!erase->IsBool()) {
            err = OpResult::Err("BAD_ARG", "erase must be true / false.");
            return false;
        }
        args.Set("erase", erase->AsBool());
    }
    return true;
}

bool ReadTerrainLayerMaterialArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                                       const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "id", args, "node");
    CopyInt(payload, "layer", args, "layer");
    CopyString(payload, "material", args, "material");
    return true;
}

/// @brief navmesh.bake の payload を引数へ写す。Operator の poll は NOT_AVAILABLE を返すので、NO_SCENE はここで返す。
bool ReadNavMeshBakeArguments(const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                              const JsonValue& payload, OpArgs& args, OpResult& err)
{
    if (ctx.activeScene == nullptr) {
        err = OpResult::Err("NO_SCENE", "No active scene.");
        return false;
    }
    CopyString(payload, "id", args, "surface");
    return true;
}

bool ReadAudioControlArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                               const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "id", args, "node");
    CopyString(payload, "action", args, "action");
    return true;
}

/// @brief ワールド系の Undo 可能な型。payload の値の型が合わないときは「無かったこと」にして Operator が文言つきで断る。
constexpr OperatorBinding WORLD_OPERATOR_BINDINGS[] = {
    {"terrain.sculpt",           "terrain.sculpt",             {}, &RegisterTerrainBrushOperators,   nullptr, nullptr, &ReadTerrainStrokeArguments},
    {"terrain.paint",            "terrain.paint",              {}, &RegisterTerrainBrushOperators,   nullptr, nullptr, &ReadTerrainStrokeArguments},
    {"terrain.ramp",             "terrain.ramp",               {}, &RegisterTerrainBrushOperators,   nullptr, nullptr, &ReadTerrainRampArguments},
    {"terrain.hole",             "terrain.hole",               {}, &RegisterTerrainBrushOperators,   nullptr, nullptr, &ReadTerrainHoleArguments},
    {"terrain.setLayerMaterial", "terrain.set_layer_material", {}, &RegisterTerrainBrushOperators,   nullptr, nullptr, &ReadTerrainLayerMaterialArguments},
    {"navmesh.bake",             "navmesh.bake_all",           {}, &RegisterRenderOperators,         nullptr, nullptr, &ReadNavMeshBakeArguments},
    {"audio.control",            "audio.control",              {}, &RegisterAudioControlOperators,   nullptr, nullptr, &ReadAudioControlArguments},
};
} /// namespace

void RegisterWorldHandlers(BusHandlerTable& table)
{
    table.AddQuery("terrain.inspect", [](BusCall& call) { return DoTerrainInspect(call.ctx, call.payload); });
    table.AddQuery("terrain.sample", [](BusCall& call) { return DoTerrainSample(call.ctx, call.payload); });
    table.AddQuery("navmesh.state", [](BusCall& call) { return DoNavMeshState(call.ctx, call.payload); });
    table.AddQuery("navmesh.path", [](BusCall& call) { return DoNavMeshPath(call.ctx, call.payload); });
    table.AddQuery("navmesh.sample", [](BusCall& call) { return DoNavMeshSample(call.ctx, call.payload); });
    table.AddQuery("environment.inspect", [](BusCall& call) { return DoEnvironmentInspect(call.ctx); });
    table.AddQuery("audio.inspect", [](BusCall& call) { return DoAudioInspect(call.ctx, call.payload); });
    table.AddQuery("ui.inspect", [](BusCall& call) { return DoUIInspect(call.ctx, call.payload); });

    AddOperatorBuilders(table, WORLD_OPERATOR_BINDINGS);
}

} /// namespace fbzz::editor::ai::bus
