/// @file    TerrainPatchIndices.hpp
/// @brief   共有境界を元の間隔に保ち、穴を保持して内部だけを粗くする。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <algorithm>
#include <cassert>
#include <vector>

namespace fbzz::scene {

/// @brief 地形の格子上でインデックスを作るパッチの範囲 (両端の頂点を含む)。
struct TerrainPatchRange {
    int x0 = 0; ///< 先頭の列
    int z0 = 0; ///< 先頭の行
    int x1 = 0; ///< 最後の列
    int z1 = 0; ///< 最後の行
};

namespace terrain_patch_detail {

/// @brief 1 パッチ分の三角形インデックスを output へ追加する作業状態。
class PatchIndexWriter {
public:
    PatchIndexWriter(const TerrainComponent& terrain, const TerrainPatchRange& range, std::vector<uint32_t>& output)
        : m_terrain(terrain), m_range(range), m_output(output), m_width(range.x1 - range.x0), m_height(range.z1 - range.z0)
        , m_hasHoleData(terrain.holeData.size() == terrain.CellCount())
    {
    }

    /// @brief 粗さ step の LOD について、パッチ全体のインデックスを追加する。
    void AppendLod(int step)
    {
        for (int z = 0; z < m_height; z += step) {
            for (int x = 0; x < m_width; x += step) {
                AppendBlock(x, z, std::min(x + step, m_width), std::min(z + step, m_height), step);
            }
        }
    }

private:
    /// @brief 区画の各辺が、細かい (または穴のある) 隣接区画と接しているか。
    struct FineEdges {
        bool left = false;   ///< 左 (x 小) の辺
        bool right = false;  ///< 右 (x 大) の辺
        bool top = false;    ///< 上 (z 大) の辺
        bool bottom = false; ///< 下 (z 小) の辺
    };

    /// @brief 格子 (x, z) の頂点番号。
    uint32_t Index(int x, int z) const { return static_cast<uint32_t>(z * (m_width + 1) + x); }

    /// @brief パッチ内のセル (x, z) が穴か。
    bool IsHole(int x, int z) const { return m_terrain.IsHoleCell(m_range.x0 + x, m_range.z0 + z); }

    /// @brief 矩形内に穴のセルが 1 つでもあるか。
    bool HasHole(int x, int z, int endX, int endZ) const
    {
        if (!m_hasHoleData) {
            return false;
        }
        for (int cz = z; cz < endZ; ++cz) {
            for (int cx = x; cx < endX; ++cx) {
                if (IsHole(cx, cz)) {
                    return true;
                }
            }
        }
        return false;
    }

    /// @brief 矩形を 2 つの三角形として追加する。
    void Quad(int x, int z, int endX, int endZ)
    {
        m_output.insert(m_output.end(),
            {Index(x, z), Index(x, endZ), Index(endX, z), Index(endX, z), Index(x, endZ), Index(endX, endZ)});
    }

    /// @brief 矩形内の元のセルを 1 つずつ追加する。skipHoles が真なら穴のセルを飛ばす。
    void AppendCells(int x, int z, int endX, int endZ, bool skipHoles)
    {
        for (int cz = z; cz < endZ; ++cz) {
            for (int cx = x; cx < endX; ++cx) {
                if (!skipHoles || !IsHole(cx, cz)) {
                    Quad(cx, cz, cx + 1, cz + 1);
                }
            }
        }
    }

    /// @brief 中心 (centerX, centerZ) から辺の 2 点へ三角形を追加する。面積ゼロの三角形は除く。
    void Triangle(int centerX, int centerZ, int ax, int az, int bx, int bz)
    {
        // 残余区画の中心が境界に載ることがあるため、鉛直な折り返しを含め XZ 面積がゼロの三角形を除く。
        const int area = (az - centerZ) * (bx - centerX) - (ax - centerX) * (bz - centerZ);
        if (area > 0) {
            m_output.insert(m_output.end(), {Index(centerX, centerZ), Index(ax, az), Index(bx, bz)});
        }
    }

    /// @brief 粗い区画を中心頂点から扇状に分割し、細かい隣接側の辺だけを元の間隔に保つ。
    void AppendFan(int x, int z, int endX, int endZ, const FineEdges& edges)
    {
        const auto [left, right, top, bottom] = edges;
        const int centerX = x + (endX - x) / 2, centerZ = z + (endZ - z) / 2;
        for (int cz = z; cz < endZ;) {
            const int next = left ? cz + 1 : endZ;
            Triangle(centerX, centerZ, x, cz, x, next);
            cz = next;
        }
        for (int cx = x; cx < endX;) {
            const int next = top ? cx + 1 : endX;
            Triangle(centerX, centerZ, cx, endZ, next, endZ);
            cx = next;
        }
        for (int cz = endZ; cz > z;) {
            const int next = right ? cz - 1 : z;
            Triangle(centerX, centerZ, endX, cz, endX, next);
            cz = next;
        }
        for (int cx = endX; cx > x;) {
            const int next = bottom ? cx - 1 : x;
            Triangle(centerX, centerZ, cx, z, next, z);
            cx = next;
        }
    }

    /// @brief 1 つの LOD 区画のインデックスを追加する。穴と細かい隣接区画に応じて分割を変える。
    void AppendBlock(int x, int z, int endX, int endZ, int step)
    {
        if (HasHole(x, z, endX, endZ)) {
            AppendCells(x, z, endX, endZ, true);
            return;
        }
        // 幅 1 セルの帯に内部頂点を置けないため、元の四角形を残して隣の粗いセルの共有辺を分割する。
        if (step == 1 || endX - x == 1 || endZ - z == 1) {
            AppendCells(x, z, endX, endZ, false);
            return;
        }
        const bool left = x == 0 || HasHole(std::max(x - step, 0), z, x, endZ);
        const bool right = endX == m_width || m_width - endX == 1 || HasHole(endX, z, std::min(endX + step, m_width), endZ);
        const bool top = endZ == m_height || m_height - endZ == 1 || HasHole(x, endZ, endX, std::min(endZ + step, m_height));
        const bool bottom = z == 0 || HasHole(x, std::max(z - step, 0), endX, z);
        if (!left && !right && !top && !bottom) {
            Quad(x, z, endX, endZ);
            return;
        }
        AppendFan(x, z, endX, endZ, {left, right, top, bottom});
    }

    const TerrainComponent& m_terrain; ///< 穴の情報を持つ地形
    TerrainPatchRange m_range;         ///< 対象パッチの範囲
    std::vector<uint32_t>& m_output;   ///< 追加先のインデックス列
    int m_width = 0;                   ///< パッチの幅 (セル数)
    int m_height = 0;                  ///< パッチの高さ (セル数)
    bool m_hasHoleData = false;        ///< 穴データが地形のセル数と一致しているか
};

} // namespace terrain_patch_detail

/// @note 解像度を保った頂点格子に三角形インデックスを追加する。境界の折れ線は全 LOD で共有する。
/// @note 穴がある区画は元のセル幅を保ち、粗い隣接区画との共有辺を分割して T 字接続を防ぐ。
inline void BuildTerrainPatchLodIndices(const TerrainComponent& terrain, const TerrainPatchRange& range, int step,
    std::vector<uint32_t>& output)
{
    assert(step > 0);
    terrain_patch_detail::PatchIndexWriter(terrain, range, output).AppendLod(step);
}
} // namespace fbzz::scene
