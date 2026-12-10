/// @file    TerrainOcclusionProofMath.hpp
/// @brief   地形の高さ場を遮蔽物として使うための証明に使う、GPU を使わない形状判定。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Frame/RenderData/Effects/RenderTerrainInput.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <span>
#include <vector>

namespace fbzz::renderer {

namespace terrain_proof_detail {

/// @brief 全三角形が正向きで、面積の合計が格子の面積ちょうどになることを確かめ、各辺を edges へ集める。
/// @param[out] edges 辺ごとの (小さい頂点, 大きい頂点, 向き) を詰めた 64 ビット値。
/// @return 範囲外の添字・反転・面積の超過・面積の不一致があれば false。
inline bool CollectTerrainEdges(const TerrainOcclusionGeometry& geometry, const TerrainGpuPatch& grid,
    std::span<const uint16_t> indices, uint64_t expectedArea, std::vector<uint64_t>& edges)
{
    uint64_t area = 0;
    edges.clear();
    edges.reserve(indices.size());
    for (size_t i = 0; i < indices.size(); i += 3) {
        const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
        if (a >= geometry.heights.size() || b >= geometry.heights.size() || c >= geometry.heights.size()) {
            return false;
        }
        const int64_t ax = a % grid.columns, az = a / grid.columns;
        const int64_t bx = b % grid.columns, bz = b / grid.columns;
        const int64_t cx = c % grid.columns, cz = c / grid.columns;
        const int64_t triangleArea = (bz - az) * (cx - ax) - (bx - ax) * (cz - az);
        if (triangleArea <= 0 || uint64_t(triangleArea) > expectedArea - area) {
            return false;
        }
        area += uint64_t(triangleArea);
        const std::array<uint32_t, 3> triangle{a,b,c};
        for (size_t e = 0; e < triangle.size(); ++e) {
            const auto from = triangle[e], to = triangle[(e + 1) % triangle.size()];
            const uint64_t key = (uint64_t(std::min(from,to)) << 32) | std::max(from,to);
            edges.push_back((key << 1) | uint64_t(from > to));
        }
    }
    return area == expectedArea;
}

/// @brief 内辺は逆向きの 2 本で対になり、外周の辺だけが 1 本で残ることを確かめる (T 字接続・重複の排除)。
/// @param[in,out] edges CollectTerrainEdges の結果。整列される。
inline bool EdgesPairUp(const TerrainGpuPatch& grid, std::vector<uint64_t>& edges)
{
    std::sort(edges.begin(), edges.end());
    for (size_t first = 0; first < edges.size();) {
        const uint64_t key = edges[first] >> 1;
        size_t end = first + 1;
        while (end < edges.size() && (edges[end] >> 1) == key) {
            ++end;
        }
        if (end - first == 2) {
            if ((edges[first] & 1u) == (edges[first + 1] & 1u)) {
                return false;
            }
        } else if (end - first == 1) {
            const auto a = uint32_t(key >> 32), b = uint32_t(key);
            const auto ax = a % grid.columns, az = a / grid.columns;
            const auto bx = b % grid.columns, bz = b / grid.columns;
            if (!((ax == 0 && bx == 0) || (ax + 1 == grid.columns && bx + 1 == grid.columns)
                || (az == 0 && bz == 0) || (az + 1 == grid.rows && bz + 1 == grid.rows))) {
                return false;
            }
        } else {
            return false;
        }
        first = end;
    }
    return true;
}

} // namespace terrain_proof_detail

/// @note 正向きの整数 XZ 面積と内辺の逆向き接続で、格子矩形の一重被覆を証明する。
/// @note 境界 fan は許可し、穴・重複・反転・T 字接続など証明できない形状は実三角形へ戻す。
/// @see Docs/design/occlusion-culling.md 地形の完全な被覆条件。
inline bool HasFullTerrainTopology(const TerrainOcclusionGeometry& geometry, const TerrainGpuPatch& grid,
    std::span<const uint16_t> indices)
{
    if (grid.columns < 2 || grid.rows < 2 || geometry.heights.size() > UINT16_MAX
        || uint64_t(grid.columns) * grid.rows != geometry.heights.size()
        || indices.empty() || indices.size() % 3 != 0) {
        return false;
    }
    const uint64_t expectedArea = uint64_t(grid.columns - 1) * (grid.rows - 1) * 2;
    if (indices.size() / 3 > expectedArea) {
        return false;
    }
    // 辺の作業領域。容量だけを再利用し、内容は CollectTerrainEdges が毎回作り直すので、スレッドごとに持てば他スレッドへの無効化は要らない。
    thread_local std::vector<uint64_t> edges;
    return terrain_proof_detail::CollectTerrainEdges(geometry, grid, indices, expectedArea, edges)
        && terrain_proof_detail::EdgesPairUp(grid, edges);
}

/// @brief 地形の XZ 平面上の軸平行な箱。y は遮蔽に使う高さ範囲 [m]。
struct TerrainVolume {
    math::Vector3 low;  ///< 箱の最小点。
    math::Vector3 high; ///< 箱の最大点。
};

/// @brief 遮蔽列の木の葉 1 枚が持てる列の最大数。
constexpr uint32_t TERRAIN_VOLUME_LEAF_CAPACITY = 8;

/// @note Sweep by X; active Z intervals are disjoint until the first overlap. Ends precede starts on shared edges.
inline bool TerrainTilesDisjoint(std::span<const TerrainVolume> tiles)
{
    FBZZ_PROFILE_SCOPE("ViewOcclusion::TerrainTileOverlap");
    struct Event {
        float x; ///< イベントの X 座標。
        size_t tile; ///< tiles 内の添字。
        bool starts; ///< 帯の開始なら真、終了なら偽。
    };
    std::vector<Event> events;
    events.reserve(tiles.size() * 2);
    for (size_t i = 0; i < tiles.size(); ++i) {
        const auto& tile = tiles[i];
        if (tile.low.x >= tile.high.x || tile.low.z >= tile.high.z) {
            continue;
        }
        events.push_back({tile.low.x, i, true});
        events.push_back({tile.high.x, i, false});
    }
    std::sort(events.begin(), events.end(), [](const Event& a, const Event& b) {
        return a.x == b.x ? a.starts < b.starts : a.x < b.x;
    });
    std::map<float, float> active;
    for (const auto& event : events) {
        const auto& tile = tiles[event.tile];
        if (!event.starts) {
            active.erase(tile.low.z);
            continue;
        }
        const auto next = active.lower_bound(tile.low.z);
        if ((next != active.end() && next->first < tile.high.z)
            || (next != active.begin() && std::prev(next)->second > tile.low.z)) {
            return false;
        }
        active.emplace_hint(next, tile.low.z, tile.high.z);
    }
    return true;
}

/// @brief 少数の列が箱の XZ 矩形を隙間なく覆うか。各帯の Z 区間が連続するときだけ１本の遮蔽列へまとめられる。
inline bool TerrainColumnsCoverFootprint(std::span<const TerrainVolume> columns, const TerrainVolume& bounds)
{
    if (columns.empty() || columns.size() > TERRAIN_VOLUME_LEAF_CAPACITY) {
        return false;
    }

    // X 境界で分けた各帯について、列の Z 区間が途切れず奥端まで続くことを確認する。
    std::array<float, 2 * TERRAIN_VOLUME_LEAF_CAPACITY> edges{};
    std::array<TerrainVolume, TERRAIN_VOLUME_LEAF_CAPACITY> sorted{};
    for (size_t i = 0; i < columns.size(); ++i) {
        sorted[i] = columns[i];
        edges[2 * i] = columns[i].low.x;
        edges[2 * i + 1] = columns[i].high.x;
    }
    const auto end = edges.begin() + columns.size() * 2;
    std::sort(edges.begin(), end);
    std::sort(sorted.begin(), sorted.begin() + columns.size(), [](const auto& a, const auto& b) {
        return a.low.z < b.low.z;
    });
    for (auto next = edges.begin() + 1; next != end; ++next) {
        const float start = *(next - 1);
        if (start == *next) {
            continue;
        }
        float coveredZ = bounds.low.z;
        for (const auto& column : std::span(sorted).first(columns.size())) {
            if (column.low.x <= start && column.high.x >= *next && column.low.z <= coveredZ) {
                coveredZ = std::max(coveredZ, column.high.z);
            }
        }
        if (coveredZ < bounds.high.z) {
            return false;
        }
    }
    return true;
}

} // namespace fbzz::renderer
