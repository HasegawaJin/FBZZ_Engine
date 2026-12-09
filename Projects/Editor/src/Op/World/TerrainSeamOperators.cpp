/// @file    TerrainSeamOperators.cpp
/// @brief   Terrain タイル境界の検証 (terrain.seam.validate) と継ぎ目ブレンドの実装。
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

OpResult ValidateTerrainSeam(OpContext& context, const OpArgs& args)
{
    auto* world = context.ctx.activeScene;
    if (!world || (context.ctx.playMode && !context.ctx.playMode->IsInEditor())) {
        return OpResult::Err("NOT_EDITABLE", "Select the terrain in the Edit Scene.");
    }
    const auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    const auto* neighbor = world->FindByGuid(args.GetString("neighbor"));
    if (!owner || !neighbor || owner == neighbor) {
        return OpResult::Err("NO_TERRAIN", "Specify separate Terrains as node and neighbor.");
    }
    constexpr float DEFAULT_HEIGHT_TOLERANCE = 0.05f;
    const float tolerance = args.GetFloat("heightTolerance", DEFAULT_HEIGHT_TOLERANCE);
    const float slopeTolerance = args.GetFloat("maxCrossSlopeDifference", 0.0f);
    if (!std::isfinite(tolerance) || !std::isfinite(slopeTolerance)) {
        return OpResult::Err("BAD_ARG", "Specify finite values for the height and angle tolerances.");
    }
    scene::FlushWorldTransforms(*world);
    TerrainSeamTile first{}, second{};
    if (!ReadSeamTile(*owner, first) || !ReadSeamTile(*neighbor, second)) {
        return OpResult::Err("INVALID_TERRAIN", "A valid axis-aligned Terrain with positive scale is required.");
    }

    // 両方の辺の格子の和集合で比べる。連続する標本の間では、差は線形になる。
    /// @see https://dev.epicgames.com/documentation/unreal-engine/landscape-technical-guide-in-unreal-engine Epic Landscape Technical Guide: Landscape Components, shared edge vertices.
    const auto seam = FindTerrainSeam(first, second);
    if (!seam) {
        return OpResult::Err("NO_SHARED_EDGE", "The specified Terrains do not share an edge.");
    }
    const auto& [a, b] = *seam;
    const double start = (std::max)(a.Origin(), b.Origin());
    const double end = (std::min)(a.End(), b.End());
    std::vector<double> positions{start, end};
    for (const auto& edge : {a, b}) {
        for (int i = 1; i + 1 < edge.Count(); ++i) {
            const double position = edge.Origin() + i * edge.Step();
            if (position > start && position < end) {
                positions.push_back(position);
            }
        }
    }
    std::sort(positions.begin(), positions.end());
    positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
    const auto worldPoint = [&](double position, double height) {
        return math::Vector3{static_cast<float>(a.alongZ ? a.Fixed() : position), static_cast<float>(height),
            static_cast<float>(a.alongZ ? position : a.Fixed())};
    };
    NatureRuleReport report;
    double maxDifference = 0.0;
    for (const double position : positions) {
        const double firstHeight = a.Height(position), secondHeight = b.Height(position);
        constexpr double LIMIT = std::numeric_limits<float>::max();
        if (!std::isfinite(firstHeight) || !std::isfinite(secondHeight)
            || std::abs(firstHeight) > LIMIT || std::abs(secondHeight) > LIMIT) {
            return OpResult::Err("INVALID_TERRAIN", "The boundary height cannot be expressed in world coordinates.");
        }
        const double difference = std::abs(firstHeight - secondHeight);
        maxDifference = (std::max)(maxDifference, difference);
        if (difference > tolerance) {
            report.Add("TERRAIN_SEAM_STEP", worldPoint(position, firstHeight), "differenceMeters", difference);
        }
    }
    int slopeSampleCount = 0;
    double maxSlopeDifference = 0.0;
    if (slopeTolerance > 0.0f) {
        for (std::size_t i = 1; i < positions.size(); ++i) {
            const double position = std::midpoint(positions[i - 1], positions[i]);
            if (position <= positions[i - 1] || position >= positions[i]) {
                continue;
            }
            const double difference = std::abs(a.CrossSlopeDegrees(position) - b.CrossSlopeDegrees(position));
            if (!std::isfinite(difference)) {
                return OpResult::Err("INVALID_TERRAIN", "The height of a triangle touching the boundary is invalid.");
            }
            ++slopeSampleCount;
            maxSlopeDifference = (std::max)(maxSlopeDifference, difference);
            if (difference > slopeTolerance) {
                report.Add("TERRAIN_SEAM_SLOPE", worldPoint(position, a.Height(position)), "slopeDegrees", difference);
            }
        }
    }
    auto data = OpData::MakeObject();
    data.Set("node", OpData(owner->instanceId));
    data.Set("neighbor", OpData(neighbor->instanceId));
    data.Set("sampleCount", OpData(static_cast<int>(positions.size())));
    data.Set("maxDifferenceMeters", OpData(maxDifference));
    data.Set("slopeSampleCount", OpData(slopeSampleCount));
    if (slopeTolerance > 0.0f) {
        data.Set("maxCrossSlopeDifferenceDegrees", OpData(maxSlopeDifference));
    }
    std::move(report).Finish(data);
    return OpResult::Data(std::move(data));
}

} // namespace

namespace terrain_ops {

/// @brief タイルのローカル XZ 座標を軸に沿って変換できるか確認する。
/// @param[in] pose 対象地形の最新のワールド Transform。
/// @return ワールドスケールが正かつ有限で、地形が回転していなければ true。
bool HasAxisAlignedTerrainAxes(const scene::Transform& pose)
{
    const auto& scale = pose.worldScale;
    const bool validScale = std::isfinite(scale.x) && std::isfinite(scale.y) && std::isfinite(scale.z)
        && scale.x > 0.0f && scale.y > 0.0f && scale.z > 0.0f;
    if (!validScale) {
        return false;
    }
    const auto& rotation = pose.worldRotation;
    return rotation.x == 0.0f && rotation.y == 0.0f && rotation.z == 0.0f && std::abs(rotation.w) == 1.0f;
}

bool ReadSeamTile(const scene::GameObject& owner, TerrainSeamTile& out)
{
    const auto* terrain = owner.GetScene()->GetComponent<scene::TerrainComponent>(owner.GetID());
    if (!terrain || !terrain->enabled || !owner.activeInHierarchy()) {
        return false;
    }

    // 辺の頂点を添字で走査するため、格子の寸法と高さの換算係数を確認する。
    if (!IsValidTerrainDimension(terrain->columns) || !IsValidTerrainDimension(terrain->rows)
        || terrain->heightData.size() != terrain->VertexCount()) {
        return false;
    }
    const bool validGridScale = std::isfinite(terrain->cellSize) && terrain->cellSize > 0.0f
        && std::isfinite(terrain->maxHeight) && terrain->maxHeight > 0.0f;
    if (!validGridScale) {
        return false;
    }

    // 境界がワールド座標の軸に沿っているときだけ、頂点間隔で共有辺を計算できる。
    const auto& pose = owner.transform;
    const auto position = pose.worldPosition;
    const bool finiteOrigin = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
    if (!finiteOrigin || !HasAxisAlignedTerrainAxes(pose)) {
        return false;
    }
    const auto scale = pose.worldScale;
    out = {terrain, position.x, position.y, position.z, static_cast<double>(scale.x) * terrain->cellSize,
        static_cast<double>(scale.z) * terrain->cellSize, static_cast<double>(scale.y) * terrain->maxHeight};
    constexpr double LIMIT = std::numeric_limits<float>::max();
    return std::abs(out.East()) <= LIMIT && std::abs(out.South()) <= LIMIT;
}

std::optional<std::pair<TerrainSeamEdge, TerrainSeamEdge>> FindTerrainSeam(const TerrainSeamTile& first, const TerrainSeamTile& second)
{
    for (const bool alongZ : {false, true}) {
        for (const bool highSide : {false, true}) {
            const TerrainSeamEdge a{first, alongZ, highSide}, b{second, alongZ, !highSide};
            const double overlap = (std::min)(a.End(), b.End()) - (std::max)(a.Origin(), b.Origin());
            if (std::abs(a.Fixed() - b.Fixed()) <= SEAM_EDGE_TOLERANCE && overlap > SEAM_EDGE_TOLERANCE) {
                return std::pair{a, b};
            }
        }
    }
    return std::nullopt;
}

void RegisterTerrainSeamOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "terrain.seam.validate";
    op.label = "Validate Terrain Seam";
    op.category = "Terrain";
    op.kind = OpKind::Query;
    op.desc = "Inspects the height and slope breaks along the shared edge of two adjacent Terrains.";
    op.params = {TerrainParameter("node", OpParamType::NodeId, "Target terrain. Defaults to the selected one.", std::string{}),
        TerrainParameter("neighbor", OpParamType::NodeId, "GUID of the adjacent terrain")};
    AddRuleRange(op, "heightTolerance", "Height tolerance [m]", 0.05f, 0.0f, 1000.0f);
    AddRuleRange(op, "maxCrossSlopeDifference", "Cross-slope tolerance [deg, 0 = off]", 0.0f, 0.0f, 180.0f);
    op.exec = ValidateTerrainSeam;
    registry.Register(std::move(op));
}

OpResult BlendTerrainSeam(OpContext& context, const OpArgs& args)
{
    auto* owner = ResolveTerrainNode(context, args.GetString("node"));
    auto& world = *context.ctx.activeScene;
    const auto* neighbor = world.FindByGuid(args.GetString("neighbor"));
    if (!owner || !neighbor || owner == neighbor || context.ctx.IsLocked(owner->GetID())) {
        return OpResult::Err("NO_TERRAIN", "Specify an editable target terrain and a separate reference terrain.");
    }
    const int requestedRows = args.GetInt("blendRows", 6);
    const float strength = args.GetFloat("strength", 1.0f), limit = args.GetFloat("maxCorrection", 8.0f);
    if (requestedRows < 1 || requestedRows > 64 || !std::isfinite(strength) || !std::isfinite(limit)) {
        return OpResult::Err("BAD_ARG", "Specify the row count and a finite correction amount.");
    }
    scene::FlushWorldTransforms(world);
    TerrainSeamTile first{}, second{};
    if (!ReadSeamTile(*owner, first) || !ReadSeamTile(*neighbor, second)) {
        return OpResult::Err("INVALID_TERRAIN", "A valid axis-aligned Terrain with positive scale is required.");
    }
    const auto seam = FindTerrainSeam(first, second);
    if (!seam) {
        return OpResult::Err("NO_SHARED_EDGE", "The specified Terrains do not share an edge.");
    }
    const auto& [a, b] = *seam;
    const double alongTolerance = (std::min)({SEAM_EDGE_TOLERANCE, a.Step() * 0.001, b.Step() * 0.001});
    if (a.Count() != b.Count() || std::abs(a.Origin() - b.Origin()) > alongTolerance
        || std::abs(a.End() - b.End()) > alongTolerance || a.CrossCount() < 3) {
        return OpResult::Err("UNALIGNED_SEAM", "The vertex grids must align along the whole shared edge on both sides, and the target needs an inner row.");
    }
    for (int vertex = 0; vertex < a.Count(); ++vertex) {
        const double firstHeight = first.y + a.HeightSample(vertex) * first.heightScale;
        const double secondHeight = second.y + b.HeightSample(vertex) * second.heightScale;
        if (!std::isfinite(firstHeight) || !std::isfinite(secondHeight) || std::abs(firstHeight - secondHeight) > 0.05) {
            return OpResult::Err("SEAM_HEIGHT_MISMATCH", "Align the shared edge heights to within 0.05 m before correcting.");
        }
    }

    const int rows = (std::min)(requestedRows, a.CrossCount() - 2);
    std::array<double, 64> weights{};
    for (int i = 0; i < rows; ++i) {
        const double t = static_cast<double>(i) / rows;
        weights[i] = 1.0 - t * t * (3.0 - 2.0 * t);
    }
    auto after = *first.terrain;
    int changed = 0;
    // 各辺の三角形の勾配は、最初の内側の行の頂点 1 つで決まる。外周の頂点は飛ばす。
    for (int vertex = 1; vertex + 1 < a.Count(); ++vertex) {
        const double middle = a.Origin() + (vertex + (a.highSide ? -0.5 : 0.5)) * a.Step();
        const double gradient = b.CrossGradient(middle);
        const double target = a.HeightSample(vertex) * first.heightScale + (a.highSide ? -1.0 : 1.0) * gradient * a.CrossStep();
        const double correction = target - a.HeightSample(vertex, 1) * first.heightScale;
        if (!std::isfinite(correction)) {
            return OpResult::Err("INVALID_TERRAIN", "The height of a triangle touching the boundary is invalid.");
        }
        const double delta = std::clamp(correction, -static_cast<double>(limit), static_cast<double>(limit)) * strength;
        if (delta == 0.0) {
            continue;
        }
        for (int i = 0; i < rows; ++i) {
            auto& height = after.heightData[a.HeightIndex(vertex, i + 1)];
            if (!std::isfinite(height)) {
                return OpResult::Err("INVALID_TERRAIN", "The height of the correction range is invalid.");
            }
            const float next = static_cast<float>(std::clamp(height + delta * weights[i] / first.heightScale, -1.0, 1.0));
            if (next != height) {
                height = next;
                ++changed;
            }
        }
    }
    if (changed == 0) {
        OpResult result;
        result.noChange = true;
        result.message = "There is nothing to correct at the boundary.";
        return result;
    }
    auto result = CommitTerrain(context, *owner, std::move(after), "Blend Terrain Seam");
    result.data = OpData::MakeObject();
    result.data.Set("changedVertices", OpData(changed));
    return result;
}

} // namespace terrain_ops

} // namespace fbzz::editor
