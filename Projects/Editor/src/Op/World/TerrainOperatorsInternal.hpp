/// @file    TerrainOperatorsInternal.hpp
/// @brief   Terrain Operator 群 (Rule / Seam / Map / Flow / Recipe / Authoring) が共有する対象解決・共通部品・型の宣言。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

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

namespace fbzz::editor::terrain_ops {

inline constexpr std::size_t MAX_REPORTED_ISSUES = 64;

class NatureRuleReport {
public:
    void Add(const char* code, const math::Vector3& position, const char* metric = nullptr,
        double value = 0.0, std::optional<double> rate = std::nullopt)
    {
        ++m_count;
        if (m_issues.AsArray().size() >= MAX_REPORTED_ISSUES) {
            return;
        }
        auto row = OpData::MakeObject();
        row.Set("code", OpData(code));
        row.Set("position", OpData(position));
        if (metric) {
            row.Set(metric, OpData(value));
        }
        if (rate) {
            row.Set("rate", OpData(*rate));
        }
        m_issues.Push(std::move(row));
    }

    bool HasRoom() const { return m_issues.AsArray().size() < MAX_REPORTED_ISSUES; }

    void Finish(OpData& data) &&
    {
        data.Set("valid", OpData(m_count == 0));
        data.Set("issueCount", OpData(m_count));
        data.Set("truncated", OpData(static_cast<std::size_t>(m_count) > m_issues.AsArray().size()));
        data.Set("issues", std::move(m_issues));
    }

private:
    OpData m_issues = OpData::MakeArray(); ///< 検出した違反の一覧。
    int m_count = 0; ///< 検出した違反の件数。
};

struct RiverSection {
    math::Vector2 left; ///< 川の断面の左岸の位置。ワールド XZ [m]。
    math::Vector2 right; ///< 川の断面の右岸の位置。ワールド XZ [m]。

    math::Vector2 Center() const { return {std::midpoint(left.x, right.x), std::midpoint(left.y, right.y)}; }
};

struct TerrainSeamTile {
    const scene::TerrainComponent* terrain; ///< ReadSeamTile で検査した非所有の地形コンポーネント。
    double x; ///< 格子原点のワールド X 座標 [m]。
    double y; ///< 格子原点のワールド Y 座標 [m]。
    double z; ///< 格子原点のワールド Z 座標 [m]。
    double stepX; ///< X 方向に隣り合う頂点のワールド間隔 [m]。
    double stepZ; ///< Z 方向に隣り合う頂点のワールド間隔 [m]。
    double heightScale; ///< 正規化した頂点の高さをワールド Y の変位 [m] へ変換する係数。

    double East() const { return x + stepX * (terrain->columns - 1); }
    double South() const { return z + stepZ * (terrain->rows - 1); }
};

struct TerrainSeamEdge {
    const TerrainSeamTile& tile; ///< 辺を持つタイル。参照先は呼び出し側が保持する。
    bool alongZ; ///< 辺が Z 方向に沿うか。false なら X 方向に沿う。
    bool highSide; ///< 辺がタイルの高い側 (東または南) か。false なら低い側。

    double Origin() const { return alongZ ? tile.z : tile.x; }
    double Step() const { return alongZ ? tile.stepZ : tile.stepX; }
    int Count() const { return alongZ ? tile.terrain->rows : tile.terrain->columns; }
    int CrossCount() const { return alongZ ? tile.terrain->columns : tile.terrain->rows; }
    double CrossStep() const { return alongZ ? tile.stepX : tile.stepZ; }
    double End() const { return Origin() + (Count() - 1) * Step(); }
    double Fixed() const { return alongZ ? (highSide ? tile.East() : tile.x) : (highSide ? tile.South() : tile.z); }

    double GridPosition(double position) const
    {
        return std::clamp((position - Origin()) / Step(), 0.0, static_cast<double>(Count() - 1));
    }

    std::size_t HeightIndex(int vertex, int inward) const
    {
        const int fixed = highSide ? CrossCount() - 1 - inward : inward;
        const int x = alongZ ? fixed : vertex;
        const int z = alongZ ? vertex : fixed;
        return static_cast<std::size_t>(z) * tile.terrain->columns + x;
    }

    double HeightSample(int vertex, int inward = 0) const
    {
        return tile.terrain->heightData[HeightIndex(vertex, inward)];
    }

    double Height(double position) const
    {
        const double grid = GridPosition(position);
        const int first = (std::min)(static_cast<int>(grid), Count() - 2);
        return tile.y + std::lerp(HeightSample(first), HeightSample(first + 1), grid - first) * tile.heightScale;
    }

    /// @note 東南の対角線では、高い辺は、横断勾配に次の行または列を使う三角形に乗る。
    /// @note 向かい合う 2 辺は、どちらも同じ正のワールド軸方向について、1 m あたりの上昇量を報告する。
    double CrossGradient(double position) const
    {
        const int first = (std::min)(static_cast<int>(GridPosition(position)), Count() - 2);
        const int vertex = highSide ? first + 1 : first;
        const double outer = HeightSample(vertex), inner = HeightSample(vertex, 1);
        if (!std::isfinite(outer) || !std::isfinite(inner)) {
            return std::numeric_limits<double>::quiet_NaN();
        }
        const double rise = highSide ? outer - inner : inner - outer;
        return rise * tile.heightScale / CrossStep();
    }

    double CrossSlopeDegrees(double position) const
    {
        return std::atan(CrossGradient(position)) * (180.0 / std::numbers::pi_v<double>);
    }
};

inline constexpr double SEAM_EDGE_TOLERANCE = 0.01;

scene::GameObject* ResolveTerrainNode(const OpContext& context, const std::string& nodeId);

bool IsValidTerrainDimension(int value);

OpParam TerrainParameter(std::string name, OpParamType type, std::string description, OpValue defaultValue = {});

void AddRuleRange(EditorOperator& op, const char* name, const char* description,
    float initial, float minimum, float maximum);

bool BuildAuthoredWater(scene::GameObject& owner, scene::WaterComponent& water,
    scene::WaterControlPointSnapshot& points, scene::WaterSplineSnapshot& mesh);

double DistanceXZ(const math::Vector2& a, const math::Vector2& b);

bool MakeRiverSections(const scene::WaterSplineSnapshot& mesh, float spacing, bool reverse,
    std::vector<RiverSection>& sections);

void RegisterRiverRuleOperator(OperatorRegistry& registry);

void RegisterTerrainReliefOperator(OperatorRegistry& registry);

/// @brief タイルのローカル XZ 座標を軸に沿って変換できるか確認する。
bool HasAxisAlignedTerrainAxes(const scene::Transform& pose);

bool ReadSeamTile(const scene::GameObject& owner, TerrainSeamTile& out);

std::optional<std::pair<TerrainSeamEdge, TerrainSeamEdge>> FindTerrainSeam(const TerrainSeamTile& first, const TerrainSeamTile& second);

void RegisterTerrainSeamOperator(OperatorRegistry& registry);

EditorOperator TerrainMutation(const char* id, const char* label);

std::string ResolveTerrainInput(const EditorContext& context, const std::string& path);

OpResult CommitTerrain(OpContext& context, scene::GameObject& go, scene::TerrainComponent after, const char* label, bool geometry = true);

bool ResolveMapSurfaces(scene::Scene& world, const scene::GameObject& owner, const OpArgs& args,
    std::vector<TerrainAnalysisSurface>& surfaces);

std::filesystem::path TerrainAuthoringAssetPath(const EditorContext& context, const std::string& requested, std::string_view suffix,
    bool allowAbsolute = false);

TerrainFlowRegion ReadFlowRegion(const OpArgs& args, const scene::GameObject& owner, float sizeDefault = 0.0f);

TerrainMapSettings ReadMapSettings(const OpArgs& args, const scene::GameObject& owner);

void AddTerrainFlowParameters(EditorOperator& op, float defaultSize);

void AddTerrainMapSamplingParameters(EditorOperator& op);

void RegisterTerrainMapOperators(OperatorRegistry& registry);

bool ReadMaterialRules(const OpArgs& args, TerrainMaterialBakeSettings& settings);

OpResult RunTerrainMaterialBake(OpContext& context, const OpArgs& args);

void ApplyRiverCarvePlan(scene::TerrainComponent& terrain, const TerrainRiverCarvePlan& plan);

TerrainFlowCarveSettings ReadFlowCarveSettings(const OpArgs& args, const scene::GameObject& owner);

OpResult RunTerrainFlowCarve(OpContext& context, const OpArgs& args, bool preview);

OpResult RunTerrainFlowNetwork(OpContext& context, const OpArgs& args, bool preview);

void RegisterNaturalTerrainOperators(OperatorRegistry& registry);

OpResult BlendTerrainSeam(OpContext& context, const OpArgs& args);

OpResult CarveTerrainRiver(OpContext& context, const OpArgs& args, bool preview);

void RegisterTerrainAuthoringOperators(OperatorRegistry& registry);

/// @brief terrain.drainage.inspect を登録する。
void RegisterTerrainDrainageOperator(OperatorRegistry& registry);

/// @brief terrain.resize を登録する。
void RegisterTerrainResizeOperator(OperatorRegistry& registry);

} // namespace fbzz::editor::terrain_ops
