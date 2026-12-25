/// @file    ClusterSimplifier.cpp
/// @brief   クラスター 1 つぶんの三角形を、外側の境界を保ったまま、およそ半分に減らす。
/// @author  Hasegawa Jin
/// @date    2026-12-24
#include "ClusterSimplifier.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>

namespace fbzz::renderer::cluster_detail {
namespace {

using math::Vector3;

/// 辺を縮める処理を繰り返す回数の上限。
constexpr size_t CLUSTER_MAX_ROUNDS = 8;

/// 三角形が潰れている (同じ頂点を 2 回使っている) か。
[[nodiscard]] bool IsDegenerate(const LocalTriangle& tri)
{
    return tri[0] == tri[1] || tri[1] == tri[2] || tri[2] == tri[0];
}

/// 正の長さと 2 頂点を、大小の比較だけで「長さ、1 つ目、2 つ目」の順に並ぶ 1 つの値へ詰める。
[[nodiscard]] uint64_t PackCandidate(float lengthSquared, uint16_t first, uint16_t second)
{
    return (static_cast<uint64_t>(std::bit_cast<uint32_t>(lengthSquared)) << 32u)
        | (static_cast<uint32_t>(first) << 16u) | second;
}

} // namespace

float ClusterSimplifier::Simplify(ClusterMesh& cluster)
{
    LoadVertices(cluster.vertices);
    m_triangles = cluster.triangles;
    const size_t target = (std::max)(size_t{1}, m_triangles.size() / 2);
    float error = 0.0f;
    for (size_t round = 0; round < CLUSTER_MAX_ROUNDS && m_triangles.size() > target; ++round) {
        const float movement = CollapseRound(target);
        if (movement == 0.0f) {
            break;
        }
        // 各ラウンドの移動量を足して、続けて縮めたときの誤差の上限にする。
        error = std::nextafter(error + movement, std::numeric_limits<float>::infinity());
    }
    if (error > 0.0f) {
        StoreResult(cluster);
    }
    return error;
}

void ClusterSimplifier::LoadVertices(std::span<const uint32_t> vertices)
{
    const size_t count = vertices.size();
    m_positions.resize(count);
    m_fixed.resize(count);
    m_skinGroups.resize(m_source.skinGroups.empty() ? 0 : count);
    for (size_t i = 0; i < count; ++i) {
        m_positions[i] = m_source.positions[vertices[i]];
        m_fixed[i] = m_source.fixedVertices[vertices[i]];
    }
    for (size_t i = 0; i < m_skinGroups.size(); ++i) {
        m_skinGroups[i] = m_source.skinGroups[vertices[i]];
    }
    m_marks.assign(count, 0);
    m_mark = 0;
    m_ring.resize(count);
    m_remap.resize(count);
}

float ClusterSimplifier::CollapseRound(size_t target)
{
    // 頂点と三角形のつながりを調べ、動かせる頂点どうしを結ぶ辺だけを候補にする。
    MeasureFaces();
    GatherCorners();
    LockIrregularVertices();
    GatherCandidates();
    std::sort(m_candidates.begin(), m_candidates.end());

    // 短い辺から順に縮める。隣り合う辺は同じラウンドで縮めないので、最初に調べた形のまま判定できる。
    std::iota(m_remap.begin(), m_remap.end(), uint16_t{0});
    m_reserved.assign(m_positions.size(), 0);
    size_t remaining = m_triangles.size();
    float maxLengthSquared = 0.0f;
    for (const uint64_t candidate : m_candidates) {
        if (remaining <= target) {
            break;
        }
        const auto first = static_cast<uint16_t>(candidate >> 16u);
        const auto second = static_cast<uint16_t>(candidate);
        if (m_reserved[first] || m_reserved[second] || !SharesTwoNeighbors(first, second)) {
            continue;
        }
        if (CanCollapse(first, second)) {
            m_remap[first] = second;
        }
        else if (CanCollapse(second, first)) {
            m_remap[second] = first;
        }
        else {
            continue;
        }
        remaining -= 2;
        maxLengthSquared = std::bit_cast<float>(static_cast<uint32_t>(candidate >> 32u));
        ReserveNeighborhood(first);
        ReserveNeighborhood(second);
    }
    if (maxLengthSquared == 0.0f) {
        return 0.0f;
    }
    ApplyRemap();
    // 候補は短い順なので、最後に縮めた辺が一番長い。
    return std::sqrt(maxLengthSquared);
}

void ClusterSimplifier::MeasureFaces()
{
    m_locked = m_fixed;
    m_normals.resize(m_triangles.size());
    for (size_t face = 0; face < m_triangles.size(); ++face) {
        const LocalTriangle& tri = m_triangles[face];
        const Vector3 normal = Vector3::Cross(m_positions[tri[1]] - m_positions[tri[0]],
            m_positions[tri[2]] - m_positions[tri[0]]);
        const float lengthSquared = normal.LengthSq();
        m_normals[face] = {normal, lengthSquared};
        if (IsDegenerate(tri) || !(lengthSquared > 0.0f)) {
            m_locked[tri[0]] = m_locked[tri[1]] = m_locked[tri[2]] = 1;
        }
    }
}

void ClusterSimplifier::GatherCorners()
{
    // 頂点ごとの個数を数え、終わりの位置に直してから、後ろの三角形から順に詰める。
    m_cornerBegin.assign(m_positions.size() + 1, 0);
    for (const LocalTriangle& tri : m_triangles) {
        ++m_cornerBegin[tri[0]];
        ++m_cornerBegin[tri[1]];
        ++m_cornerBegin[tri[2]];
    }
    std::partial_sum(m_cornerBegin.begin(), m_cornerBegin.end(), m_cornerBegin.begin());
    m_corners.resize(m_triangles.size() * 3);
    for (size_t face = m_triangles.size(); face-- > 0;) {
        const LocalTriangle& tri = m_triangles[face];
        const auto index = static_cast<uint16_t>(face);
        m_corners[--m_cornerBegin[tri[2]]] = {index, tri[0], tri[1]};
        m_corners[--m_cornerBegin[tri[1]]] = {index, tri[2], tri[0]};
        m_corners[--m_cornerBegin[tri[0]]] = {index, tri[1], tri[2]};
    }
}

void ClusterSimplifier::LockIrregularVertices()
{
    for (size_t vertex = 0; vertex < m_locked.size(); ++vertex) {
        if (!m_locked[vertex] && !HasClosedRing(static_cast<uint16_t>(vertex))) {
            m_locked[vertex] = 1;
        }
    }
}

bool ClusterSimplifier::HasClosedRing(uint16_t vertex)
{
    const auto corners = CornersOf(vertex);
    if (corners.size() < 3) {
        return false;
    }
    // 三角形ごとに「次の頂点」から「前の頂点」へ進む。同じ頂点から 2 回進めるなら、辺を同じ向きの 2 枚が使っている。
    ++m_mark;
    for (const Corner& corner : corners) {
        if (m_marks[corner.next] == m_mark) {
            return false;
        }
        m_marks[corner.next] = m_mark;
        m_ring[corner.next] = corner.previous;
    }
    // 全部の三角形をちょうど 1 回ずつ通って戻れば、周りが 1 つの輪になっている。
    const uint16_t start = corners.front().next;
    uint16_t current = start;
    for (size_t step = 1; step <= corners.size(); ++step) {
        if (m_marks[current] != m_mark) {
            return false;
        }
        current = m_ring[current];
        if (current == start) {
            return step == corners.size();
        }
    }
    return false;
}

void ClusterSimplifier::GatherCandidates()
{
    m_candidates.clear();
    for (size_t vertex = 0; vertex < m_locked.size(); ++vertex) {
        if (m_locked[vertex]) {
            continue;
        }
        const auto first = static_cast<uint16_t>(vertex);
        for (const Corner& corner : CornersOf(first)) {
            // 動かせる頂点の周りでは、どの隣も「次の頂点」としてちょうど 1 回出てくる。
            const uint16_t second = corner.next;
            if (second <= first || m_locked[second]
                || (!m_skinGroups.empty() && m_skinGroups[first] != m_skinGroups[second])) {
                continue;
            }
            const float lengthSquared = (m_positions[first] - m_positions[second]).LengthSq();
            if (std::isfinite(lengthSquared) && lengthSquared > 0.0f) {
                m_candidates.push_back(PackCandidate(lengthSquared, first, second));
            }
        }
    }
}

bool ClusterSimplifier::SharesTwoNeighbors(uint16_t first, uint16_t second)
{
    ++m_mark;
    for (const Corner& corner : CornersOf(second)) {
        m_marks[corner.next] = m_mark;
    }
    size_t count = 0;
    for (const Corner& corner : CornersOf(first)) {
        if (m_marks[corner.next] != m_mark) {
            continue;
        }
        if (count == m_shared.size()) {
            return false;
        }
        m_shared[count++] = corner.next;
    }
    return count == m_shared.size();
}

bool ClusterSimplifier::CanCollapse(uint16_t from, uint16_t to) const
{
    for (const Corner& corner : CornersOf(from)) {
        if (corner.next == to || corner.previous == to) {
            continue;
        }
        // 残る三角形が共通の 2 頂点を結ぶなら、縮めた先に同じ三角形がないかを調べる。
        if ((corner.next == m_shared[0] && corner.previous == m_shared[1])
            || (corner.next == m_shared[1] && corner.previous == m_shared[0])) {
            for (const Corner& other : CornersOf(to)) {
                if ((other.next == corner.next && other.previous == corner.previous)
                    || (other.next == corner.previous && other.previous == corner.next)) {
                    return false;
                }
            }
        }
        // 隅の順番を元の三角形のまま変えずに、縮めた後の法線を求める。
        LocalTriangle tri = m_triangles[corner.face];
        *std::find(tri.begin(), tri.end(), from) = to;
        const Vector3 before = m_normals[corner.face].normal;
        const Vector3 after = Vector3::Cross(m_positions[tri[1]] - m_positions[tri[0]],
            m_positions[tri[2]] - m_positions[tri[0]]);
        if (m_source.preserveXZ && !((before.y > 0.0f && after.y > 0.0f)
            || (before.y < 0.0f && after.y < 0.0f))) {
            return false;
        }
        const double lengthProduct = static_cast<double>(m_normals[corner.face].lengthSquared) * after.LengthSq();
        if (!std::isfinite(lengthProduct) || lengthProduct <= 0.0
            || Vector3::Dot(before, after) <= 0.25 * std::sqrt(lengthProduct)) {
            return false;
        }
    }
    return true;
}

void ClusterSimplifier::ReserveNeighborhood(uint16_t vertex)
{
    m_reserved[vertex] = 1;
    for (const Corner& corner : CornersOf(vertex)) {
        m_reserved[corner.next] = 1;
    }
}

void ClusterSimplifier::ApplyRemap()
{
    size_t write = 0;
    for (LocalTriangle tri : m_triangles) {
        const bool originallyDegenerate = IsDegenerate(tri);
        for (uint16_t& vertex : tri) {
            vertex = m_remap[vertex];
        }
        if (originallyDegenerate || !IsDegenerate(tri)) {
            m_triangles[write++] = tri;
        }
    }
    m_triangles.resize(write);
}

void ClusterSimplifier::StoreResult(ClusterMesh& cluster)
{
    // 使われなくなった頂点を詰め、局所番号を振り直す。
    std::fill(m_reserved.begin(), m_reserved.end(), uint8_t{0});
    for (const LocalTriangle& tri : m_triangles) {
        m_reserved[tri[0]] = m_reserved[tri[1]] = m_reserved[tri[2]] = 1;
    }
    size_t count = 0;
    for (size_t vertex = 0; vertex < cluster.vertices.size(); ++vertex) {
        if (m_reserved[vertex]) {
            m_remap[vertex] = static_cast<uint16_t>(count);
            cluster.vertices[count++] = cluster.vertices[vertex];
        }
    }
    cluster.vertices.resize(count);
    cluster.triangles.resize(m_triangles.size());
    for (size_t face = 0; face < m_triangles.size(); ++face) {
        const LocalTriangle& tri = m_triangles[face];
        cluster.triangles[face] = {m_remap[tri[0]], m_remap[tri[1]], m_remap[tri[2]]};
    }
}

} // namespace fbzz::renderer::cluster_detail
