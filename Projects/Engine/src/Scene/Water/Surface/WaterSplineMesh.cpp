/// @file    WaterSplineMesh.cpp
/// @brief   水域三角形の共有中点による細分化と実効セル幅を求める。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Engine/Scene/Water/Surface/WaterSplineMesh.hpp>
#include <Engine/Scene/Water/Surface/WaterSpline.hpp>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

namespace fbzz::scene {
namespace {
constexpr size_t MAX_TRIANGLES = 65536;
constexpr unsigned MAX_REFINEMENT_LEVELS = 10;

double EdgeLengthSquared(const WaterSplineVertex& a, const WaterSplineVertex& b)
{
    const double x = static_cast<double>(a.worldPosition.x) - b.worldPosition.x;
    const double z = static_cast<double>(a.worldPosition.z) - b.worldPosition.z;
    return x * x + z * z;
}

float MaximumEdgeLength(const WaterSplineSnapshot& snapshot)
{
    double squared = 0.0;
    for (const auto& triangle : snapshot.triangles) for (size_t edge = 0; edge < 3; ++edge) {
        const auto& a = snapshot.vertices[triangle.indices[edge]];
        const auto& b = snapshot.vertices[triangle.indices[(edge + 1) % 3]];
        squared = (std::max)(squared, EdgeLengthSquared(a, b));
    }
    return static_cast<float>((std::min)(std::sqrt(squared), static_cast<double>(std::numeric_limits<float>::max())));
}

WaterSplineVertex Midpoint(const WaterSplineVertex& a, const WaterSplineVertex& b)
{
    WaterSplineVertex vertex;
    vertex.localPosition = a.localPosition * 0.5f + b.localPosition * 0.5f;
    vertex.worldPosition = a.worldPosition * 0.5f + b.worldPosition * 0.5f;
    vertex.worldVelocity = a.worldVelocity * 0.5f + b.worldVelocity * 0.5f;
    vertex.baseHeightOffset = a.baseHeightOffset * 0.5f + b.baseHeightOffset * 0.5f;
    vertex.depth = a.depth * 0.5f + b.depth * 0.5f;
    vertex.riverDistance = a.riverDistance * 0.5f + b.riverDistance * 0.5f;
    vertex.horizonMaterialWeight = a.horizonMaterialWeight * 0.5f + b.horizonMaterialWeight * 0.5f;
    vertex.riverTravelTime = a.riverTravelTime * 0.5f + b.riverTravelTime * 0.5f;
    vertex.riverShortTravelTime = a.riverShortTravelTime * 0.5f + b.riverShortTravelTime * 0.5f;
    return vertex;
}

bool ValidTriangle(const std::vector<WaterSplineVertex>& vertices, WaterSplineTriangle& triangle)
{
    const auto& a = vertices[triangle.indices[0]];
    const auto& b = vertices[triangle.indices[1]];
    const auto& c = vertices[triangle.indices[2]];
    const double bx = static_cast<double>(b.worldPosition.x) - a.worldPosition.x;
    const double bz = static_cast<double>(b.worldPosition.z) - a.worldPosition.z;
    const double cx = static_cast<double>(c.worldPosition.x) - a.worldPosition.x;
    const double cz = static_cast<double>(c.worldPosition.z) - a.worldPosition.z;
    const double determinant = bx * cz - bz * cx;
    if (!std::isfinite(determinant) || std::abs(determinant) <= 1.0e-12) {
        return false;
    }
    const double bh = static_cast<double>(b.baseHeightOffset) - a.baseHeightOffset;
    const double ch = static_cast<double>(c.baseHeightOffset) - a.baseHeightOffset;
    const double dx = (bh * cz - ch * bz) / determinant;
    const double dz = (bx * ch - cx * bh) / determinant;
    if (!std::isfinite(dx) || !std::isfinite(dz)
        || std::abs(dx) > std::numeric_limits<float>::max() || std::abs(dz) > std::numeric_limits<float>::max()) {
        return false;
    }
    triangle.baseHeightGradient = {static_cast<float>(dx), static_cast<float>(dz)};
    return true;
}

/// @brief 1 段階分の細分化の作業状態。元の頂点を複製し、共有中点と新しい三角形を溜める。
class RefinementPass {
public:
    explicit RefinementPass(const WaterSplineSnapshot& snapshot)
        : m_snapshot(snapshot), m_vertices(snapshot.vertices)
    {
        m_triangles.reserve((std::min)(snapshot.triangles.size() * 2u, MAX_TRIANGLES));
    }

    /// @brief 辺長が limitSquared を超える辺だけを分割して全三角形を作り直す。
    /// @return 頂点・三角形の上限を超えたときは false。
    bool Run(double limitSquared)
    {
        for (const auto& source : m_snapshot.triangles) {
            if (!SplitTriangle(source, limitSquared)) {
                return false;
            }
        }
        return true;
    }

    /// @brief 作った三角形が全て退化していないことを確かめ、勾配を更新する。
    bool Validate()
    {
        for (auto& triangle : m_triangles) {
            if (!ValidTriangle(m_vertices, triangle)) {
                return false;
            }
        }
        return true;
    }

    /// @brief 結果をスナップショットへ移す。
    void Commit(WaterSplineSnapshot& snapshot)
    {
        snapshot.vertices = std::move(m_vertices);
        snapshot.triangles = std::move(m_triangles);
    }

private:
    /// @brief 辺 (a, b) の共有中点の頂点番号を返す。無ければ作る。上限を超えたら m_overBudget を立てる。
    uint32_t MidpointIndex(uint32_t a, uint32_t b)
    {
        const uint64_t key = (static_cast<uint64_t>((std::min)(a, b)) << 32u) | (std::max)(a, b);
        if (const auto found = m_midpoints.find(key); found != m_midpoints.end()) {
            return found->second;
        }
        if (m_vertices.size() >= WATER_SPLINE_MAX_VERTICES) {
            m_overBudget = true;
            return uint32_t{0};
        }
        const auto index = static_cast<uint32_t>(m_vertices.size());
        m_vertices.push_back(Midpoint(m_snapshot.vertices[a], m_snapshot.vertices[b]));
        m_midpoints.emplace(key, index);
        return index;
    }

    /// @brief 三角形 (x, y, z) を元の勾配のまま追加する。
    void Emit(const WaterSplineTriangle& source, uint32_t x, uint32_t y, uint32_t z)
    {
        m_triangles.push_back({{x, y, z}, source.baseHeightGradient});
    }

    /// @brief 三角形 1 つを、長い辺の数 (0〜3) に応じて分割する。
    /// @return 上限を超えたら false。
    bool SplitTriangle(const WaterSplineTriangle& source, double limitSquared)
    {
        // 隣接する三角形では共有辺の分割有無が一致する。
        bool split[3]{};
        size_t splitCount = 0;
        for (size_t edge = 0; edge < 3; ++edge) {
            const auto& a = m_snapshot.vertices[source.indices[edge]];
            const auto& b = m_snapshot.vertices[source.indices[(edge + 1) % 3]];
            split[edge] = EdgeLengthSquared(a, b) > limitSquared;
            splitCount += split[edge] ? 1u : 0u;
        }
        if (m_triangles.size() + splitCount + 1 > MAX_TRIANGLES) {
            m_overBudget = true;
            return false;
        }
        if (splitCount == 0) {
            m_triangles.push_back(source);
            return true;
        }

        // 分割する辺が AB、BC、CA の順になるよう、最初の頂点を決める。
        size_t first = 0;
        if (splitCount == 1) {
            while (!split[first]) {
                ++first;
            }
        } else if (splitCount == 2) {
            while (!split[first] || !split[(first + 1) % 3]) {
                ++first;
            }
        }
        // 各辺の中点の頂点を求める。数が上限を超えたら打ち切る。
        const uint32_t a = source.indices[first];
        const uint32_t b = source.indices[(first + 1) % 3];
        const uint32_t c = source.indices[(first + 2) % 3];
        const uint32_t ab = MidpointIndex(a, b);
        const uint32_t bc = splitCount >= 2 ? MidpointIndex(b, c) : 0;
        const uint32_t ca = splitCount == 3 ? MidpointIndex(c, a) : 0;
        if (m_overBudget) {
            return false;
        }
        EmitSplit(source, splitCount, {a, b, c}, {ab, bc, ca});
        return true;
    }

    /// @brief 分割する辺の数に応じて、三角形を作り直す。corners は A、B、C、mids は AB、BC、CA の中点。
    void EmitSplit(const WaterSplineTriangle& source, size_t splitCount,
        const std::array<uint32_t, 3>& corners, const std::array<uint32_t, 3>& mids)
    {
        const auto [a, b, c] = corners;
        const auto [ab, bc, ca] = mids;
        if (splitCount == 1) {
            Emit(source, a, ab, c);
            Emit(source, ab, b, c);
        } else if (splitCount == 2) {
            Emit(source, ab, b, bc);
            if (EdgeLengthSquared(m_vertices[a], m_vertices[bc]) < EdgeLengthSquared(m_vertices[ab], m_vertices[c])) {
                Emit(source, a, ab, bc);
                Emit(source, a, bc, c);
            } else {
                Emit(source, a, ab, c);
                Emit(source, ab, bc, c);
            }
        } else {
            Emit(source, a, ab, ca);
            Emit(source, ab, b, bc);
            Emit(source, ca, bc, c);
            Emit(source, ab, bc, ca);
        }
    }

public:
    /// @brief 頂点または三角形の上限を超えたか。
    bool OverBudget() const
    {
        return m_overBudget;
    }

private:
    const WaterSplineSnapshot& m_snapshot; ///< 細分化の元のスナップショット。
    std::vector<WaterSplineVertex> m_vertices; ///< 元の頂点と、追加した中点。
    std::vector<WaterSplineTriangle> m_triangles; ///< 作り直した三角形。
    std::unordered_map<uint64_t, uint32_t> m_midpoints; ///< 辺 (小さい番号 << 32 | 大きい番号) ごとの中点の頂点番号。
    bool m_overBudget = false; ///< 頂点または三角形の上限を超えたか。
};
}

void RefineWaterSplineMesh(WaterSplineSnapshot& snapshot, float maximumWorldCellSize)
{
    assert(std::isfinite(maximumWorldCellSize) && maximumWorldCellSize > 0.0f);
    snapshot.meshQualityLimited = false;
    snapshot.maximumWorldEdgeLength = MaximumEdgeLength(snapshot);
    for (unsigned level = 0; level < MAX_REFINEMENT_LEVELS
        && snapshot.maximumWorldEdgeLength > maximumWorldCellSize; ++level) {
        // 目標の辺間隔を最後に試す前に、残りの分割予算を長い辺から使う。
        const double edgeLimit = (std::max)(static_cast<double>(maximumWorldCellSize),
            0.5 * static_cast<double>(snapshot.maximumWorldEdgeLength));
        RefinementPass pass(snapshot);
        pass.Run(edgeLimit * edgeLimit);
        // 上限を超えたら品質を制限した印を付けて終わる。
        // 大きなworld原点で中点が端点へ丸められる場合は、最後の可逆な全段階を保持する。
        if (pass.OverBudget() || !pass.Validate()) {
            snapshot.meshQualityLimited = true;
            break;
        }
        pass.Commit(snapshot);
        snapshot.maximumWorldEdgeLength = MaximumEdgeLength(snapshot);
    }
    if (snapshot.maximumWorldEdgeLength > maximumWorldCellSize) {
        snapshot.meshQualityLimited = true;
    }
}
}
