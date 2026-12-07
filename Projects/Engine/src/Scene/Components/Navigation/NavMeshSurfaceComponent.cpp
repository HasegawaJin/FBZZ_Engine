/// @file    NavMeshSurfaceComponent.cpp
/// @brief   NavMeshPolygon と NavMesh のメソッド実装 (重心・内外判定・距離計算・ポリゴン登録・近傍検索・オフメッシュリンク)。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#include "Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace fbzz::scene {

math::Vector3 NavMeshPolygon::Center() const
{
    math::Vector3 sum = math::Vector3::ZERO;
    for (const auto& v : vertices) {
        sum += v;
    }
    return vertices.empty() ? sum : sum / static_cast<float>(vertices.size());
}

/// Crossing number 法: 点から +X 方向への半直線とポリゴン各エッジの交差回数を数え、
/// 奇数なら内部・偶数なら外部と判定する。
bool NavMeshPolygon::ContainsXZ(float x, float z) const
{
    bool inside = false;
    const size_t n = vertices.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = vertices[i].x, zi = vertices[i].z;
        const float xj = vertices[j].x, zj = vertices[j].z;
        if (((zi > z) != (zj > z)) &&
            (x < (xj - xi) * (z - zi) / (zj - zi) + xi)) {
            inside = !inside;
        }
    }
    return inside;
}

/// 各エッジ (線分) までの XZ 平面上の距離の 2 乗のうち最小値を返す。
float NavMeshPolygon::DistanceSqXZ(float x, float z) const
{
    float best = std::numeric_limits<float>::max();
    const size_t n = vertices.size();
    for (size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = vertices[i].x, zi = vertices[i].z;
        const float xj = vertices[j].x, zj = vertices[j].z;

        const float ex = xj - xi, ez = zj - zi;
        const float lenSq = ex * ex + ez * ez;

        float t = lenSq > 0.0f ? ((x - xi) * ex + (z - zi) * ez) / lenSq : 0.0f;
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);

        const float px = xi + t * ex, pz = zi + t * ez;
        const float dx = x - px, dz = z - pz;
        const float distSq = dx * dx + dz * dz;
        if (distSq < best) {
            best = distSq;
        }
    }
    return best;
}

void NavMesh::SetPolygons(std::vector<NavMeshPolygon> polygons)
{
    m_polygons = std::move(polygons);
    SetOffMeshLinks({});
    m_polygonNodes.clear();
    std::vector<PolygonNode> leaves;
    leaves.reserve(m_polygons.size());
    for (size_t index = 0; index < m_polygons.size(); ++index) {
        const auto& vertices = m_polygons[index].vertices;
        if (vertices.empty()) {
            continue;
        }
        PolygonNode bounds{FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX, 0, 0, index};
        float previousZ = vertices.back().z;
        for (const auto& vertex : vertices) {
            const float dz = std::abs(vertex.z - previousZ);
            // 既存の float 交差計算で積の overflow や極短辺の丸めがあり得るメッシュは線形探索する。
            if (!(std::abs(vertex.x) <= 1e15f && std::abs(vertex.z) <= 1e15f)
                || (dz != 0.0f && dz < 1e-12f)) {
                return;
            }
            bounds.minX = std::min(bounds.minX, vertex.x);
            bounds.minZ = std::min(bounds.minZ, vertex.z);
            bounds.maxX = std::max(bounds.maxX, vertex.x);
            bounds.maxZ = std::max(bounds.maxZ, vertex.z);
            previousZ = vertex.z;
        }
        // float の線分補間で端点の外へ丸められる範囲まで含める。
        const float padX = 8.0f * FLT_EPSILON * std::max({1.0f, std::abs(bounds.minX), std::abs(bounds.maxX)});
        const float padZ = 8.0f * FLT_EPSILON * std::max({1.0f, std::abs(bounds.minZ), std::abs(bounds.maxZ)});
        bounds.minX -= padX;
        bounds.minZ -= padZ;
        bounds.maxX += padX;
        bounds.maxZ += padZ;
        leaves.push_back(bounds);
    }
    if (leaves.empty()) {
        return;
    }
    m_polygonNodes.reserve(leaves.size() * 2 - 1);
    BuildPolygonNode(leaves, 0, leaves.size());
}

size_t NavMesh::BuildPolygonNode(std::vector<PolygonNode>& leaves, size_t begin, size_t end)
{
    const size_t nodeIndex = m_polygonNodes.size();
    PolygonNode node = leaves[begin];
    m_polygonNodes.push_back(node);
    if (end - begin == 1) {
        return nodeIndex;
    }
    for (size_t i = begin + 1; i < end; ++i) {
        node.minX = std::min(node.minX, leaves[i].minX);
        node.minZ = std::min(node.minZ, leaves[i].minZ);
        node.maxX = std::max(node.maxX, leaves[i].maxX);
        node.maxZ = std::max(node.maxZ, leaves[i].maxZ);
    }
    const bool splitX = node.maxX - node.minX >= node.maxZ - node.minZ;
    const size_t middle = begin + (end - begin) / 2;
    std::nth_element(leaves.begin() + begin, leaves.begin() + middle, leaves.begin() + end,
        [splitX](const PolygonNode& a, const PolygonNode& b) {
            return splitX ? a.minX + a.maxX < b.minX + b.maxX : a.minZ + a.maxZ < b.minZ + b.maxZ;
        });
    node.polygonIndex = SIZE_MAX;
    node.left = BuildPolygonNode(leaves, begin, middle);
    node.right = BuildPolygonNode(leaves, middle, end);
    m_polygonNodes[nodeIndex] = node;
    return nodeIndex;
}

float NavMesh::PolygonNode::DistanceSqXZ(const math::Vector3& pos) const
{
    // 点が箱の内側にある軸の距離は 0。外へはみ出した軸だけを二乗して足せば、箱に含まれるどの多角形よりも近いか等しい距離の二乗になる。
    const float dx = std::max({minX - pos.x, pos.x - maxX, 0.0f});
    const float dz = std::max({minZ - pos.z, pos.z - maxZ, 0.0f});
    return dx * dx + dz * dz;
}

int NavMesh::FindNearestPolygon(const math::Vector3& pos, float distanceLimit) const
{
    size_t best = SIZE_MAX;
    size_t bestInside = SIZE_MAX;
    float bestDistSq = distanceLimit;
    const auto checkPolygon = [&](size_t index) {
        const auto& poly = m_polygons[index];
        if (poly.ContainsXZ(pos.x, pos.z)) {
            bestInside = std::min(bestInside, index);
        } else if (bestInside == SIZE_MAX) {
            const float distSq = poly.DistanceSqXZ(pos.x, pos.z);
            if (distSq < bestDistSq || (best != SIZE_MAX && distSq == bestDistSq && index < best)) {
                bestDistSq = distSq;
                best = index;
            }
        }
    };
    if (m_polygonNodes.empty() || !std::isfinite(pos.x) || !std::isfinite(pos.z)) {
        for (size_t index = 0; index < m_polygons.size() && bestInside == SIZE_MAX; ++index) {
            checkPolygon(index);
        }
    } else {
        const auto visit = [&](auto&& self, size_t index, float lowerBound) -> void {
            if (lowerBound > (bestInside == SIZE_MAX ? bestDistSq : 0.0f)) {
                return;
            }
            const PolygonNode& node = m_polygonNodes[index];
            if (node.polygonIndex != SIZE_MAX) {
                checkPolygon(node.polygonIndex);
                return;
            }
            const float leftBound = m_polygonNodes[node.left].DistanceSqXZ(pos);
            const float rightBound = m_polygonNodes[node.right].DistanceSqXZ(pos);
            if (leftBound <= rightBound) {
                self(self, node.left, leftBound);
                self(self, node.right, rightBound);
            } else {
                self(self, node.right, rightBound);
                self(self, node.left, leftBound);
            }
        };
        visit(visit, 0, m_polygonNodes.front().DistanceSqXZ(pos));
    }
    if (bestInside != SIZE_MAX) {
        return static_cast<int>(bestInside);
    }
    return best == SIZE_MAX ? -1 : static_cast<int>(best);
}

void NavMesh::SetOffMeshLinks(std::vector<OffMeshConnection> links)
{
    m_offMeshLinks = std::move(links);
    m_linksByPolygon.clear();
    if (m_offMeshLinks.empty()) {
        return;
    }
    m_linksByPolygon.resize(m_polygons.size());
    for (size_t index = 0; index < m_offMeshLinks.size(); ++index) {
        const auto& link = m_offMeshLinks[index];
        const size_t a = static_cast<size_t>(link.polyA);
        const size_t b = static_cast<size_t>(link.polyB);
        if (a >= m_polygons.size() || b >= m_polygons.size()) {
            continue;
        }
        m_linksByPolygon[a].push_back(index);
        if (link.bidirectional && b != a) {
            m_linksByPolygon[b].push_back(index);
        }
    }
}

} // namespace fbzz::scene
