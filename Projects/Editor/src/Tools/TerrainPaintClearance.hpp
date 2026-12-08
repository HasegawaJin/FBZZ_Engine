/// @file    TerrainPaintClearance.hpp
/// @brief   水際と地形マスクの境界を使う配置距離判定。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include "TerrainScatter.hpp"
#include <unordered_map>
namespace fbzz::scene { struct WaterComponent; }
namespace fbzz::editor {
struct TerrainPaintEdge {
    math::Vector3 a, b; ///< 線分の端点。ワールド座標 [m]。
};
struct TerrainPaintEdgeIndex {
    float cellSize = 4; ///< 索引の格子セルの一辺 [m]。
    int minX = 0, minZ = 0, maxX = -1, maxZ = -1; ///< 索引が覆うセル範囲。
    std::unordered_map<uint64_t, std::vector<size_t>> cells; ///< セルごとの、通過する線分の番号。
    std::vector<size_t> global; ///< 特定のセルに属さず常に調べる線分の番号。
};
struct TerrainPaintClearance {
    std::vector<TerrainPaintEdge> water, paths; ///< 水際の線分と道の境界の線分。
    TerrainPaintEdgeIndex waterIndex, pathIndex; ///< 水際の索引と道の境界の索引。
    bool budgetExceeded = false; ///< 調べる作業量の予算を超えたか。true なら結果は不完全で配置に使えない。
    /// @brief 位置が水際から指定の距離以内にあるか。
    /// @param[in] position ワールド座標 [m]。
    /// @param[in] distance 調べる距離 [m]。
    /// @return 水際の線分に距離以内に近ければ true。
    [[nodiscard]] bool NearWater(const math::Vector3& position, float distance) const;
    /// @return 垂直方向の余裕を含む、元の 16 段の海岸線までの距離。見つからなければ 1,000,000 m。
    [[nodiscard]] float WaterDistance(const math::Vector3& position, float radius) const;
    [[nodiscard]] bool NearPath(const math::Vector3& position, float distance) const;
    /// @return ワールド XZ の半径内で最も近い海岸線の点。垂直方向の絞り込みはしない。
    [[nodiscard]] bool NearestWater(const math::Vector3& position, float radius, math::Vector3& nearest) const;
    [[nodiscard]] float PathDistance(const math::Vector3& position, float radius) const;
};
/// @param[in,out] remainingWork 輪郭セルと水面境界の区間を調べるための共有予算。検査した分を差し引く。null なら無制限。
/// @param[in] includeFiniteWaterOutlines 同じワールド座標の水面境界を別タイルで索引に登録済みなら false。
/// @return budgetExceeded を立てた結果は不完全で、配置に使ってはならない。
[[nodiscard]] TerrainPaintClearance BuildTerrainPaintClearance(const scene::TerrainComponent& terrain,
    const scene::Transform& transform, const TerrainScatterBrush& region, std::span<const int> excludedLayers,
    std::span<const std::pair<const scene::WaterComponent*, const scene::Transform*>> water, float waterMargin,
    float pathMargin, bool combinePathLayers = false, std::size_t* remainingWork = nullptr,
    bool includeFiniteWaterOutlines = true);
} // namespace fbzz::editor
