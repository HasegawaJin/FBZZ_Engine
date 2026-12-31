/// @file    TerrainRuleOperators.cpp
/// @brief   Terrain の自然さ検証 Operator (川・地形起伏) の実装と登録。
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

constexpr std::size_t MAX_RIVER_SAMPLES = 8192;

constexpr std::size_t MAX_RIVER_TERRAIN_QUERIES = 1048576;

constexpr float DEFAULT_RIVER_SAMPLE_SPACING = 2.0f;

constexpr float DEFAULT_MAX_UPHILL_RISE = 0.1f;

constexpr float DEFAULT_MAX_BURIED_DEPTH = 0.1f;

constexpr float DEFAULT_MAX_BED_GAP = 0.5f;

constexpr float DEFAULT_MAX_OUTLET_DIFFERENCE = 0.5f;

constexpr float DEFAULT_MAX_DOWNHILL_GRADE = 0.25f;

constexpr float DEFAULT_MAX_WIDTH_CHANGE_RATE = 0.35f;

constexpr float DEFAULT_MAX_DEPTH_CHANGE_RATE = 0.25f;

constexpr float DEFAULT_BANK_PROBE_OFFSET = 2.0f;

constexpr float DEFAULT_MAX_TERRAIN_SLOPE = 60.0f;

constexpr float DEFAULT_MIN_ISOLATED_RELIEF = 2.0f;

OpResult ValidateRiverRules(OpContext& context, const OpArgs& args)
{
    auto* world = context.ctx.activeScene;
    if (!world || (context.ctx.playMode && !context.ctx.playMode->IsInEditor())) {
        return OpResult::Err("NOT_EDITABLE", "Select the river in the Edit Scene.");
    }
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    auto* water = owner ? owner->GetComponent<scene::WaterComponent>() : nullptr;
    if (!water || !owner->activeInHierarchy() || !water->enabled
        || !IsRiverSurface(water->surfaceShape)) {
        return OpResult::Err("NO_RIVER", "Specify a valid Spline River.");
    }

    const float spacing = args.GetFloat("sampleSpacing", DEFAULT_RIVER_SAMPLE_SPACING);
    const float maxUphillRise = args.GetFloat("maxUphillRise", DEFAULT_MAX_UPHILL_RISE);
    const float maxBuriedDepth = args.GetFloat("maxBuriedDepth", DEFAULT_MAX_BURIED_DEPTH);
    const float maxBedGap = args.GetFloat("maxBedGap", DEFAULT_MAX_BED_GAP);
    const float maxOutletDifference = args.GetFloat("maxOutletHeightDifference", DEFAULT_MAX_OUTLET_DIFFERENCE);
    const float maxDownhillGrade = args.GetFloat("maxDownhillGrade", DEFAULT_MAX_DOWNHILL_GRADE);
    const float maxWidthChangeRate = args.GetFloat("maxWidthChangeRate", DEFAULT_MAX_WIDTH_CHANGE_RATE);
    const float maxDepthChangeRate = args.GetFloat("maxDepthChangeRate", DEFAULT_MAX_DEPTH_CHANGE_RATE);
    const float minBankRise = args.GetFloat("minBankRise", 0.0f);
    const float bankProbeOffset = args.GetFloat("bankProbeOffset", DEFAULT_BANK_PROBE_OFFSET);
    for (const float value : {spacing, maxUphillRise, maxBuriedDepth, maxBedGap, maxOutletDifference,
            maxDownhillGrade, maxWidthChangeRate, maxDepthChangeRate, minBankRise, bankProbeOffset})
        if (!std::isfinite(value)) {
            return OpResult::Err("BAD_ARG", "Specify finite values for the inspection thresholds.");
        }

    scene::FlushWorldTransforms(*world);
    scene::WaterControlPointSnapshot points;
    scene::WaterSplineSnapshot mesh;
    if (!BuildAuthoredWater(*owner, *water, points, mesh)) {
        return OpResult::Err("INVALID_RIVER", "Check the river control points, transform and water surface shape.");
    }
    const bool forward = std::any_of(points.points.begin(), points.points.end(),
        [](const auto& point) { return point.flowSpeed > 0.0f; });
    const bool reverse = std::any_of(points.points.begin(), points.points.end(),
        [](const auto& point) { return point.flowSpeed < 0.0f; });
    const bool mixed = forward && reverse;
    std::vector<RiverSection> sections;
    if (!MakeRiverSections(mesh, spacing, reverse && !mixed, sections)) {
        return OpResult::Err("SAMPLE_BUDGET", "The samples exceeded the limit. Increase sampleSpacing or split the river.");
    }

    const auto terrainId = args.GetString("terrain");
    std::vector<std::pair<const scene::GameObject*, const scene::TerrainComponent*>> grounds;
    for (auto id : world->GetEntities<scene::TerrainComponent>()) {
        const auto* ground = world->GetGameObject(id);
        const auto* terrain = world->GetComponent<scene::TerrainComponent>(id);
        if (ground && ground->activeInHierarchy() && terrain && terrain->enabled
            && (terrainId.empty() || ground->instanceId == terrainId)) {
            grounds.emplace_back(ground, terrain);
        }
    }
    if (!terrainId.empty() && grounds.empty()) {
        return OpResult::Err("NO_TERRAIN", "The specified valid Terrain was not found.");
    }
    const auto groundSamplesPerSection = minBankRise > 0.0f ? 3u : 1u;
    if (grounds.size() > MAX_RIVER_TERRAIN_QUERIES / (sections.size() * groundSamplesPerSection)) {
        return OpResult::Err("SAMPLE_BUDGET", "The terrain query limit was exceeded. Specify terrain or increase sampleSpacing.");
    }

    const auto sampleTerrain = [&](const math::Vector2& xz) {
        float height = -std::numeric_limits<float>::infinity();
        for (const auto& [ground, terrain] : grounds) {
            scene::TerrainSurfaceSample sample;
            if (scene::TrySampleTerrainWorld(*terrain, ground->transform, xz.x, xz.y, sample)) {
                height = (std::max)(height, sample.position.y);
            }
        }
        return height;
    };

    NatureRuleReport report;
    float lowestOffset = std::numeric_limits<float>::infinity();
    math::Vector3 downstream;
    scene::WaterSplineSample previousSample;
    double previousWidth = 0.0;
    int terrainSampleCount = 0;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const auto& section = sections[i];
        const auto xz = section.Center();
        scene::WaterSplineSample sample;
        if (!scene::TrySampleWaterSpline(mesh, xz.x, xz.y, sample)) {
            return OpResult::Err("INVALID_RIVER", "Cannot get the water surface along the river centerline.");
        }
        const math::Vector3 position{xz.x, sample.baseHeight, xz.y};
        if (mixed && i == 0) {
            report.Add("MIXED_FLOW", position);
        }
        lowestOffset = (std::min)(lowestOffset, sample.baseHeightOffset);
        const double rise = static_cast<double>(sample.baseHeightOffset) - lowestOffset;
        if (!mixed && rise > maxUphillRise) {
            report.Add("UPHILL", position, "differenceMeters", rise);
        }
        downstream = position;

        const double width = DistanceXZ(section.left, section.right);
        if (i != 0) {
            const double distance = DistanceXZ(xz, sections[i - 1].Center());
            const auto checkRate = [&](const char* code, double change, float limit) {
                if (limit > 0.0f && distance > 0.0 && change > limit * distance) {
                    report.Add(code, position, "differenceMeters", change, change / distance);
                }
            };
            if (!mixed) {
                checkRate("STEEP_DROP", static_cast<double>(previousSample.baseHeightOffset) - sample.baseHeightOffset, maxDownhillGrade);
            }
            checkRate("ABRUPT_WIDTH", std::abs(width - previousWidth), maxWidthChangeRate);
            checkRate("ABRUPT_DEPTH", std::abs(static_cast<double>(sample.depth) - previousSample.depth), maxDepthChangeRate);
        }
        previousWidth = width;
        previousSample = sample;

        const float terrainHeight = sampleTerrain(xz);
        if (!std::isfinite(terrainHeight)) {
            report.Add("MISSING_TERRAIN", position);
            continue;
        }
        ++terrainSampleCount;
        const double groundAboveWater = static_cast<double>(terrainHeight) - sample.baseHeight;
        const double bedGap = -groundAboveWater - sample.depth;
        if (groundAboveWater > maxBuriedDepth) {
            report.Add("BURIED_SURFACE", position, "differenceMeters", groundAboveWater);
        }
        if (bedGap > maxBedGap) {
            report.Add("FLOATING_BED", position, "differenceMeters", bedGap);
        }

        if (minBankRise <= 0.0f || width <= 0.0) {
            continue;
        }
        const double offset = 2.0 * bankProbeOffset / width;
        for (const auto& edge : {section.left, section.right}) {
            const double x = edge.x + (static_cast<double>(edge.x) - xz.x) * offset;
            const double z = edge.y + (static_cast<double>(edge.y) - xz.y) * offset;
            constexpr double MAX_COORDINATE = std::numeric_limits<float>::max();
            if (std::abs(x) > MAX_COORDINATE || std::abs(z) > MAX_COORDINATE) {
                report.Add("MISSING_BANK_TERRAIN", position);
                continue;
            }
            const math::Vector2 probe{static_cast<float>(x), static_cast<float>(z)};
            const float height = sampleTerrain(probe);
            if (!std::isfinite(height)) {
                report.Add("MISSING_BANK_TERRAIN", {probe.x, position.y, probe.y});
                continue;
            }
            const double relief = static_cast<double>(height) - terrainHeight;
            if (relief < minBankRise) {
                report.Add("LOW_BANK", {probe.x, height, probe.y}, "differenceMeters", minBankRise - relief);
            }
        }
    }

    const auto outletId = args.GetString("outlet");
    if (!outletId.empty() && !mixed) {
        auto* outlet = world->FindByGuid(outletId);
        auto* target = outlet ? outlet->GetComponent<scene::WaterComponent>() : nullptr;
        if (!target || !outlet->activeInHierarchy() || !target->enabled
            || IsRiverSurface(target->surfaceShape)) {
            return OpResult::Err("INVALID_OUTLET", "Specify a valid lake, rectangular water body or Horizon sea as the outlet.");
        }

        bool inside = false;
        float outletHeight = outlet->transform.worldPosition.y;
        if (IsLakeSurface(target->surfaceShape)) {
            scene::WaterControlPointSnapshot outletPoints;
            scene::WaterSplineSnapshot outletMesh;
            if (!BuildAuthoredWater(*outlet, *target, outletPoints, outletMesh)) {
                return OpResult::Err("INVALID_OUTLET", "Check the shape of the outlet lake.");
            }
            scene::WaterSplineSample sample;
            inside = scene::TrySampleWaterSpline(outletMesh, downstream.x, downstream.z, sample);
            if (inside) {
                outletHeight = sample.baseHeight;
            }
        } else {
            // 流れと波は、作った出口の足跡には関係しない。
            scene::WaterComponent flat;
            flat.extentX = target->extentX;
            flat.extentZ = target->extentZ;
            flat.farOceanEnabled = target->farOceanEnabled;
            flat.enableGerstnerWaves = false;
            flat.waveCount = 0;
            if (!scene::IsWaterSurfaceSupported(flat, outlet->transform)) {
                return OpResult::Err("INVALID_OUTLET", "Check the dimensions and transform of the outlet.");
            }
            inside = scene::WaterSurfaceContainsXZ(flat, outlet->transform, downstream.x, downstream.z, 0.0f);
        }
        const double difference = static_cast<double>(downstream.y) - outletHeight;
        if (!inside) {
            report.Add("OUTLET_OUTSIDE", downstream);
        } else if (std::abs(difference) > maxOutletDifference) {
            report.Add("OUTLET_HEIGHT", downstream, "differenceMeters", difference);
        }
    }

    auto data = OpData::MakeObject();
    data.Set("node", OpData(owner->instanceId));
    data.Set("name", OpData(owner->name));
    data.Set("flowDirection", OpData(mixed ? "mixed" : reverse ? "reverse" : "forward"));
    data.Set("sampleCount", OpData(static_cast<int>(sections.size())));
    data.Set("terrainSampleCount", OpData(terrainSampleCount));
    std::move(report).Finish(data);
    return OpResult::Data(std::move(data));
}

OpResult ValidateTerrainRelief(OpContext& context, const OpArgs& args)
{
    auto* world = context.ctx.activeScene;
    if (!world || (context.ctx.playMode && !context.ctx.playMode->IsInEditor())) {
        return OpResult::Err("NOT_EDITABLE", "Select the terrain in the Edit Scene.");
    }
    const auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    const auto* terrain = owner ? world->GetComponent<scene::TerrainComponent>(owner->GetID()) : nullptr;
    if (!terrain || !owner->activeInHierarchy() || !terrain->enabled) {
        return OpResult::Err("NO_TERRAIN", "Specify a valid Terrain.");
    }

    const float maxSlope = args.GetFloat("maxSlopeDegrees", DEFAULT_MAX_TERRAIN_SLOPE);
    const float minRelief = args.GetFloat("minIsolatedRelief", DEFAULT_MIN_ISOLATED_RELIEF);
    if (!std::isfinite(maxSlope) || !std::isfinite(minRelief)) {
        return OpResult::Err("BAD_ARG", "Specify finite values for the inspection thresholds.");
    }
    // 起伏を測る前に、格子の頂点と穴の配列が寸法と一致することを確認する。
    constexpr char INVALID_HEIGHT_FIELD[] = "The terrain dimensions or height field are invalid.";
    if (!IsValidTerrainDimension(terrain->columns) || !IsValidTerrainDimension(terrain->rows)
        || terrain->heightData.size() != terrain->VertexCount()) {
        return OpResult::Err("INVALID_TERRAIN", INVALID_HEIGHT_FIELD);
    }
    if (!terrain->holeData.empty() && terrain->holeData.size() != terrain->CellCount()) {
        return OpResult::Err("INVALID_TERRAIN", INVALID_HEIGHT_FIELD);
    }
    const bool validGridScale = std::isfinite(terrain->cellSize) && terrain->cellSize > 0.0f
        && std::isfinite(terrain->maxHeight) && terrain->maxHeight > 0.0f;
    if (!validGridScale) {
        return OpResult::Err("INVALID_TERRAIN", INVALID_HEIGHT_FIELD);
    }

    float minHeight = terrain->heightData.front();
    float maxHeight = minHeight;
    for (const float height : terrain->heightData) {
        if (!std::isfinite(height)) {
            return OpResult::Err("INVALID_TERRAIN", "The height field contains non-finite values.");
        }
        minHeight = (std::min)(minHeight, height);
        maxHeight = (std::max)(maxHeight, height);
    }

    scene::FlushWorldTransforms(*world);
    const auto& pose = owner->transform;
    const auto up = pose.worldRotation * math::Vector3::UP;
    math::Vector3 normal;
    if (!scene::TryTerrainNormalToWorld(pose, math::Vector3::UP, normal)
        || std::abs(up.x) > 0.00001f || std::abs(up.z) > 0.00001f) {
        return OpResult::Err("INVALID_TRANSFORM", "A valid world transform of an upright terrain is required.");
    }
    const float cell = terrain->cellSize;
    for (const float x : {0.0f, (terrain->columns - 1) * cell}) {
        for (const float z : {0.0f, (terrain->rows - 1) * cell}) {
            for (const float y : {minHeight * terrain->maxHeight, maxHeight * terrain->maxHeight}) {
                const auto corner = ToTerrainWorld(pose, {x, y, z});
                if (!std::isfinite(corner.x) || !std::isfinite(corner.y) || !std::isfinite(corner.z)) {
                    return OpResult::Err("INVALID_TRANSFORM", "The world bounds of the terrain are non-finite.");
                }
            }
        }
    }

    constexpr double RADIANS_PER_DEGREE = std::numbers::pi_v<double> / 180.0;
    const double gradeLimit = std::tan(maxSlope * RADIANS_PER_DEGREE);
    // ハイトフィールドは float の標本を持つため、境界ちょうどの値は、その丸めと tan() を経ても保たれなければならない。
    const double gradeLimitSquared = gradeLimit * gradeLimit * (1.0 + 8.0 * std::numeric_limits<float>::epsilon());
    const double dx = static_cast<double>(cell) * std::abs(pose.worldScale.x);
    const double dz = static_cast<double>(cell) * std::abs(pose.worldScale.z);
    const double heightScale = static_cast<double>(terrain->maxHeight) * pose.worldScale.y * up.y;
    const auto height = [&](int x, int z) {
        return terrain->heightData[static_cast<std::size_t>(z) * terrain->columns + x];
    };
    const auto gradeSquared = [&](double xRise, double zRise) {
        const double xGrade = xRise * heightScale / dx;
        const double zGrade = zRise * heightScale / dz;
        return xGrade * xGrade + zGrade * zGrade;
    };
    const auto worldPoint = [&](float x, float z, float h) {
        return ToTerrainWorld(pose, {x * cell, h * terrain->maxHeight, z * cell});
    };

    NatureRuleReport report;
    int checkedCells = 0;
    int checkedVertices = 0;
    for (int z = 0; z + 1 < terrain->rows; ++z) {
        for (int x = 0; x + 1 < terrain->columns; ++x) {
            if (terrain->IsHoleCell(x, z)) {
                continue;
            }
            const double center = height(x, z);
            const double east = height(x + 1, z);
            const double south = height(x, z + 1);
            if (maxSlope > 0.0f) {
                ++checkedCells;
                const double diagonal = height(x + 1, z + 1);
                // TerrainSurfaceQuery はセルを東南の辺で分割する。
                const double grade = (std::max)(gradeSquared(east - center, south - center),
                    gradeSquared(diagonal - south, diagonal - east));
                if (grade > gradeLimitSquared) {
                    const auto position = report.HasRoom()
                        ? worldPoint(x + 0.5f, z + 0.5f, static_cast<float>(std::midpoint(east, south))) : math::Vector3{};
                    const double angle = report.HasRoom() ? std::atan(std::sqrt(grade)) / RADIANS_PER_DEGREE : 0.0;
                    report.Add("STEEP_TERRAIN", position, "slopeDegrees", angle);
                }
            }
            if (minRelief <= 0.0f || x == 0 || z == 0 || terrain->IsHoleCell(x - 1, z)
                || terrain->IsHoleCell(x, z - 1) || terrain->IsHoleCell(x - 1, z - 1)) {
                continue;
            }
            ++checkedVertices;
            const auto [lowest, highest] = std::minmax({east, south,
                static_cast<double>(height(x - 1, z)), static_cast<double>(height(x, z - 1))});
            const double difference = center > highest ? (center - highest) * heightScale
                : center < lowest ? (center - lowest) * heightScale : 0.0;
            if (std::abs(difference) >= minRelief) {
                const auto position = report.HasRoom() ? worldPoint(static_cast<float>(x), static_cast<float>(z), static_cast<float>(center)) : math::Vector3{};
                report.Add(difference > 0.0 ? "ISOLATED_SPIKE" : "ISOLATED_PIT", position, "differenceMeters", difference);
            }
        }
    }
    auto data = OpData::MakeObject();
    data.Set("node", OpData(owner->instanceId));
    data.Set("name", OpData(owner->name));
    data.Set("sampleCount", OpData(checkedCells + checkedVertices));
    data.Set("checkedCells", OpData(checkedCells));
    data.Set("checkedVertices", OpData(checkedVertices));
    std::move(report).Finish(data);
    return OpResult::Data(std::move(data));
}

} // namespace

namespace terrain_ops {

bool BuildAuthoredWater(scene::GameObject& owner, scene::WaterComponent& water,
    scene::WaterControlPointSnapshot& points, scene::WaterSplineSnapshot& mesh)
{
    points = scene::ResolveWaterControlPointAuthoring(*owner.GetScene(), owner.GetID(), water, water.pointRuntimeMode);
    return points.valid && scene::BuildWaterSplineSnapshot(water.surfaceShape, points.points,
        water.splineSamplesPerSegment, owner.transform, mesh, {water.buoyancyDepth, water.splineMeshCellSize, water.lakeIslandPoints});
}

double DistanceXZ(const math::Vector2& a, const math::Vector2& b)
{
    return std::hypot(static_cast<double>(a.x) - b.x, static_cast<double>(a.y) - b.y);
}

bool MakeRiverSections(const scene::WaterSplineSnapshot& mesh, float spacing, bool reverse,
    std::vector<RiverSection>& sections)
{
    const auto& outline = mesh.outlineIndices;
    const auto stationCount = outline.size() / 2;
    for (std::size_t i = 0; i < stationCount; ++i) {
        const auto& left = mesh.vertices[outline[i]].worldPosition;
        const auto& right = mesh.vertices[outline[outline.size() - 1 - i]].worldPosition;
        const RiverSection section{{left.x, left.z}, {right.x, right.z}};
        if (!sections.empty()) {
            const auto previous = sections.back();
            const double steps = std::ceil(DistanceXZ(section.Center(), previous.Center()) / spacing);
            if (steps > MAX_RIVER_SAMPLES - sections.size()) {
                return false;
            }
            for (std::size_t step = 1; step < static_cast<std::size_t>(steps); ++step) {
                const float t = static_cast<float>(step) / static_cast<float>(steps);
                sections.push_back({{std::lerp(previous.left.x, section.left.x, t), std::lerp(previous.left.y, section.left.y, t)},
                    {std::lerp(previous.right.x, section.right.x, t), std::lerp(previous.right.y, section.right.y, t)}});
            }
        }
        if (sections.size() == MAX_RIVER_SAMPLES) {
            return false;
        }
        sections.push_back(section);
    }
    if (reverse) {
        std::reverse(sections.begin(), sections.end());
    }
    return true;
}

void RegisterRiverRuleOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "terrain.river.validate";
    op.label = "Validate River Nature Rules";
    op.category = "Terrain";
    op.kind = OpKind::Query;
    op.desc = "Inspects the Spline River flow direction, drop, changes of width and depth, riverbed, banks and the specified outlet.";
    op.params = {
        TerrainParameter("node", OpParamType::NodeId, "Target river. Defaults to the selected one.", std::string{}),
        TerrainParameter("terrain", OpParamType::NodeId, "Limit to the specified terrain. If omitted, all valid terrains", std::string{}),
        TerrainParameter("outlet", OpParamType::NodeId, "Lake, rectangular water body or Horizon sea at the downstream end. If omitted, an open end", std::string{}),
    };
    AddRuleRange(op, "sampleSpacing", "Sample spacing [m]", DEFAULT_RIVER_SAMPLE_SPACING, 0.1f, 100.0f);
    AddRuleRange(op, "maxUphillRise", "Max uphill rise [m]", DEFAULT_MAX_UPHILL_RISE, 0.0f, 1000.0f);
    AddRuleRange(op, "maxBuriedDepth", "Max buried depth [m]", DEFAULT_MAX_BURIED_DEPTH, 0.0f, 1000.0f);
    AddRuleRange(op, "maxBedGap", "Max bed gap [m]", DEFAULT_MAX_BED_GAP, 0.0f, 1000.0f);
    AddRuleRange(op, "maxOutletHeightDifference", "Max outlet height difference [m]", DEFAULT_MAX_OUTLET_DIFFERENCE, 0.0f, 1000.0f);
    AddRuleRange(op, "maxDownhillGrade", "Max downhill grade [m/m, 0 = off]", DEFAULT_MAX_DOWNHILL_GRADE, 0.0f, 1000.0f);
    AddRuleRange(op, "maxWidthChangeRate", "Max width change [m/m, 0 = off]", DEFAULT_MAX_WIDTH_CHANGE_RATE, 0.0f, 1000.0f);
    AddRuleRange(op, "maxDepthChangeRate", "Max depth change [m/m, 0 = off]", DEFAULT_MAX_DEPTH_CHANGE_RATE, 0.0f, 1000.0f);
    AddRuleRange(op, "minBankRise", "Min bank rise [m, 0 = off]", 0.0f, 0.0f, 1000.0f);
    AddRuleRange(op, "bankProbeOffset", "Bank probe offset [m]", DEFAULT_BANK_PROBE_OFFSET, 0.0f, 1000.0f);
    op.exec = ValidateRiverRules;
    registry.Register(std::move(op));
}

void RegisterTerrainReliefOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "terrain.relief.validate";
    op.label = "Validate Terrain Relief";
    op.category = "Terrain";
    op.kind = OpKind::Query;
    op.desc = "Inspects steep slopes and isolated bumps and dips of the Terrain height field.";
    op.params = {TerrainParameter("node", OpParamType::NodeId, "Target terrain. Defaults to the selected one", std::string{})};
    AddRuleRange(op, "maxSlopeDegrees", "Max slope [deg, 0 = off]", DEFAULT_MAX_TERRAIN_SLOPE, 0.0f, 89.9f);
    AddRuleRange(op, "minIsolatedRelief", "Min isolated relief [m, 0 = off]", DEFAULT_MIN_ISOLATED_RELIEF, 0.0f, 1000.0f);
    op.exec = ValidateTerrainRelief;
    registry.Register(std::move(op));
}

} // namespace terrain_ops

} // namespace fbzz::editor
