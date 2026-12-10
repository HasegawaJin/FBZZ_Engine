/// @file    WaterZoneSnapshot.cpp
/// @brief   水域ゾーンの三角形の厳密な和集合と河口属性を、上限付きで構築する。
/// @author  Hasegawa Jin
/// @date    2026-10-07
#include <Engine/Scene/Water/Surface/WaterZoneSnapshot.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Water/Surface/WaterSplineMesh.hpp>
#include <Core/Logger/Logger.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <utility>

namespace fbzz::scene {
namespace {
constexpr std::size_t MAX_ZONE_SOURCES = 32;
constexpr std::size_t MAX_ZONE_MOUTHS = 32;
constexpr std::size_t MAX_ZONE_TRIANGLES = 65536;
constexpr std::size_t MAX_ZONE_VERTICES = WATER_SPLINE_MAX_VERTICES;
constexpr std::size_t MAX_ZONE_WORK = 4'000'000;

struct Point2 {
    double x = 0.0;
    double z = 0.0;
    bool generatedIntersection = false;
};

struct Bounds2 {
    double minX = std::numeric_limits<double>::infinity();
    double minZ = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double maxZ = -std::numeric_limits<double>::infinity();
};

struct Triangle2 {
    std::array<Point2, 3> points{};
};

struct Polygon2 {
    std::vector<Point2> points;
};

struct MouthGeometry {
    WaterZoneMouthInput input;
    WaterSplineSample receiverEndpoint;
    std::vector<Triangle2> corridor;
};

struct TriangleNode {
    Bounds2 bounds;
    std::uint32_t left = 0;
    std::uint32_t right = 0;
    std::uint32_t first = 0;
    std::uint32_t count = 0;
};

double Cross(const Point2& a, const Point2& b, const Point2& c)
{
    return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}

double SignedArea(const std::vector<Point2>& points)
{
    if (points.size() < 3) {
        return 0.0;
    }
    const Point2& origin = points.front();
    double area = 0.0;
    for (std::size_t i = 1; i + 1 < points.size(); ++i) {
        area += Cross(origin, points[i], points[i + 1]);
    }
    return area * 0.5;
}

/// @brief 座標の単精度丸め誤差を覆う半径を返す。
double FloatRoundingRadius(const Point2& point)
{
    const auto halfStep = [](double coordinate) {
        const float value = static_cast<float>(coordinate);
        const float nextUp = std::nextafter(value, std::numeric_limits<float>::infinity());
        const float nextDown = std::nextafter(value, -std::numeric_limits<float>::infinity());
        const double up = std::isfinite(nextUp) ? std::abs(static_cast<double>(nextUp) - value) : 0.0;
        const double down = std::isfinite(nextDown) ? std::abs(static_cast<double>(value) - nextDown) : 0.0;
        return (std::max)(up, down) * 0.5;
    };
    return std::hypot(halfStep(point.x), halfStep(point.z));
}

/// @brief 出力する単精度メッシュで 2 点が区別できないかを判定する。
/// @note 呼び出し側では少なくとも一方がクリッピングで生成された交点であることも確認する。
bool FloatRoundoffEquivalent(const Point2& a, const Point2& b)
{
    if (static_cast<float>(a.x) != static_cast<float>(b.x)
        || static_cast<float>(a.z) != static_cast<float>(b.z)) {
        return false;
    }
    return std::hypot(a.x - b.x, a.z - b.z)
        <= FloatRoundingRadius(a) + FloatRoundingRadius(b);
}

Bounds2 Bounds(const Triangle2& triangle)
{
    Bounds2 bounds;
    for (const Point2& point : triangle.points) {
        bounds.minX = (std::min)(bounds.minX, point.x);
        bounds.minZ = (std::min)(bounds.minZ, point.z);
        bounds.maxX = (std::max)(bounds.maxX, point.x);
        bounds.maxZ = (std::max)(bounds.maxZ, point.z);
    }
    return bounds;
}

Bounds2 Bounds(const Polygon2& polygon)
{
    Bounds2 bounds;
    for (const Point2& point : polygon.points) {
        bounds.minX = (std::min)(bounds.minX, point.x);
        bounds.minZ = (std::min)(bounds.minZ, point.z);
        bounds.maxX = (std::max)(bounds.maxX, point.x);
        bounds.maxZ = (std::max)(bounds.maxZ, point.z);
    }
    return bounds;
}

bool Intersects(const Bounds2& a, const Bounds2& b, double epsilon)
{
    return a.minX <= b.maxX + epsilon && a.maxX + epsilon >= b.minX
        && a.minZ <= b.maxZ + epsilon && a.maxZ + epsilon >= b.minZ;
}

bool NormalizeTriangle(Triangle2& triangle, double areaEpsilon)
{
    const double area = Cross(triangle.points[0], triangle.points[1], triangle.points[2]);
    if (!std::isfinite(area) || std::abs(area) <= areaEpsilon) {
        return false;
    }
    if (area < 0.0) {
        std::swap(triangle.points[1], triangle.points[2]);
    }
    return true;
}

/// @brief 向き判定の丸め誤差を考慮し、点が線分の端点を除く内部にあるかを判定する。
/// @note 行列式の誤差境界は積の項の大きさに比例させる。形状を併合する許容値は使わない。
/// @see Jonathan Richard Shewchuk, “Adaptive Precision Floating-Point Arithmetic and Fast Robust Predicates for Computational Geometry,” Robust Orientation Tests: https://www.cs.cmu.edu/~quake/robust.html
bool PointWithinSegmentRoundoff(const Point2& a, const Point2& b, const Point2& point)
{
    const double dx = b.x - a.x;
    const double dz = b.z - a.z;
    const double lengthSquared = dx * dx + dz * dz;
    if (!std::isfinite(lengthSquared) || lengthSquared <= 0.0) {
        return false;
    }
    const double projection = ((point.x - a.x) * dx + (point.z - a.z) * dz) / lengthSquared;
    if (!std::isfinite(projection) || projection <= 0.0 || projection >= 1.0) {
        return false;
    }
    const double left = dx * (point.z - a.z);
    const double right = dz * (point.x - a.x);
    const double cross = left - right;
    const double roundoffBound = 8.0 * std::numeric_limits<double>::epsilon()
        * (std::abs(left) + std::abs(right));
    return std::abs(cross) <= roundoffBound;
}

/// @brief クリッピング後の多角形から重複頂点と、向き判定の丸め誤差内で共線となる頂点を取り除く。
/// @note 形状を併合する許容値は重複にだけ適用する。共線の除去には、端点間に厳密に入り、行列式が丸め誤差内に収まることが必要。
void CleanPolygon(Polygon2& polygon, double epsilon)
{
    if (polygon.points.size() < 2) {
        return;
    }
    std::vector<Point2> clean;
    clean.reserve(polygon.points.size());
    for (const Point2& point : polygon.points) {
        if (clean.empty()) {
            clean.push_back(point);
            continue;
        }
        const Point2& previous = clean.back();
        if (std::hypot(point.x - previous.x, point.z - previous.z) > epsilon) {
            clean.push_back(point);
        }
    }
    if (clean.size() > 1) {
        const Point2& first = clean.front();
        const Point2& last = clean.back();
        if (std::hypot(first.x - last.x, first.z - last.z) <= epsilon) {
            clean.pop_back();
        }
    }
    bool removedCollinear = true;
    while (removedCollinear && clean.size() >= 3) {
        removedCollinear = false;
        for (std::size_t i = 0; i < clean.size(); ++i) {
            const Point2& previous = clean[(i + clean.size() - 1) % clean.size()];
            const Point2& current = clean[i];
            const Point2& next = clean[(i + 1) % clean.size()];
            if (!PointWithinSegmentRoundoff(previous, next, current)) {
                continue;
            }
            clean.erase(clean.begin() + static_cast<std::ptrdiff_t>(i));
            removedCollinear = true;
            break;
        }
    }
    polygon.points = std::move(clean);
}

/// @brief 直線 a→b が作る半平面。orientation を掛けた符号付き距離が 0 以上の側を内側とする。
struct HalfPlane {
    Point2 a; ///< 直線の始点。
    Point2 b; ///< 直線の終点。
    double orientation = 1.0; ///< 符号付き距離に掛ける向き (1 または -1)。
};

/// @brief 多角形を半平面で切り、内側 (keepInside が真) または外側の断片を output へ出す。
/// @return 演算予算を超えたときは false。
bool ClipHalfPlane(const Polygon2& input, const HalfPlane& plane, bool keepInside, double epsilon,
    std::size_t& work, Polygon2& output)
{
    output.points.clear();
    if (input.points.empty()) {
        return true;
    }
    output.points.reserve(input.points.size() + 1);
    const auto signedDistance = [&](const Point2& point) { return plane.orientation * Cross(plane.a, plane.b, point); };
    for (std::size_t i = 0; i < input.points.size(); ++i) {
        if (++work > MAX_ZONE_WORK) {
            return false;
        }
        const Point2& current = input.points[i];
        const Point2& next = input.points[(i + 1) % input.points.size()];
        const double currentDistance = signedDistance(current);
        const double nextDistance = signedDistance(next);
        const bool currentInside = currentDistance >= 0.0;
        const bool nextInside = nextDistance >= 0.0;
        const bool currentKept = currentInside == keepInside;
        const bool nextKept = nextInside == keepInside;
        if (currentKept) {
            output.points.push_back(current);
        }
        if (currentInside != nextInside) {
            const double denominator = currentDistance - nextDistance;
            if (std::isfinite(denominator) && std::abs(denominator) > 1.0e-20) {
                const double t = (std::clamp)(currentDistance / denominator, 0.0, 1.0);
                output.points.push_back({current.x + (next.x - current.x) * t,
                    current.z + (next.z - current.z) * t, true});
            }
        }
        if (!currentKept && nextKept && nextInside == currentInside) {
            output.points.push_back(next);
        }
    }
    CleanPolygon(output, epsilon);
    return true;
}

bool SubtractTriangle(const Polygon2& subject, const Triangle2& clip, double epsilon,
    std::size_t& work, std::vector<Polygon2>& remainder, Polygon2* intersection = nullptr)
{
    if (intersection) {
        intersection->points.clear();
    }
    Polygon2 inside = subject;
    Polygon2 outside;
    std::vector<Polygon2> pieces;
    pieces.reserve(3);
    for (std::size_t edge = 0; edge < 3 && inside.points.size() >= 3; ++edge) {
        Polygon2 nextInside;
        const HalfPlane plane{clip.points[edge], clip.points[(edge + 1) % 3], 1.0};
        if (!ClipHalfPlane(inside, plane, false, epsilon, work, outside)
            || !ClipHalfPlane(inside, plane, true, epsilon, work, nextInside)) {
            return false;
        }
        if (outside.points.size() >= 3) {
            const double area = SignedArea(outside.points);
            if (!std::isfinite(area)) {
                return false;
            }
            if (area != 0.0) {
                pieces.push_back(std::move(outside));
            }
        }
        outside = {};
        inside = std::move(nextInside);
    }
    if (intersection && inside.points.size() >= 3) {
        const double area = SignedArea(inside.points);
        if (!std::isfinite(area)) {
            return false;
        }
        if (area != 0.0) {
            *intersection = std::move(inside);
        }
    }
    remainder.insert(remainder.end(), std::make_move_iterator(pieces.begin()),
        std::make_move_iterator(pieces.end()));
    if (remainder.size() > MAX_ZONE_TRIANGLES) {
        return false;
    }
    return true;
}

/// @brief 三角形の集合で断片を切るときの扱い。
enum class ClipMode {
    SUBTRACT, ///< 重なる部分を捨て、外側だけを残す。
    SPLIT, ///< 重なる部分も 1 つの断片として残す。
};

bool ClipByIndex(ClipMode mode, std::vector<Polygon2>& fragments, const std::vector<Triangle2>& clips,
    const class TriangleIndex& index, double epsilon, std::size_t& work);

class TriangleIndex {
public:
    bool Build(std::span<const Triangle2> triangles)
    {
        m_triangles.assign(triangles.begin(), triangles.end());
        m_order.resize(m_triangles.size());
        std::iota(m_order.begin(), m_order.end(), 0u);
        m_nodes.clear();
        m_nodes.reserve(m_triangles.size() * 2);
        if (!m_order.empty()) {
            BuildNode(0, static_cast<std::uint32_t>(m_order.size()));
        }
        return m_nodes.size() <= MAX_ZONE_TRIANGLES * 2;
    }

    template<typename F>
    bool Query(const Bounds2& bounds, double epsilon, F&& callback, std::size_t& work) const
    {
        if (m_nodes.empty()) {
            return true;
        }
        std::array<std::uint32_t, 64> stack{};
        std::size_t stackSize = 1;
        stack[0] = 0;
        while (stackSize > 0) {
            const std::uint32_t nodeIndex = stack[--stackSize];
            if (nodeIndex >= m_nodes.size()) {
                return false;
            }
            const TriangleNode& node = m_nodes[nodeIndex];
            if (!Intersects(bounds, node.bounds, epsilon)) {
                continue;
            }
            if (node.count == 0) {
                if (stackSize + 2 > stack.size()) {
                    return false;
                }
                stack[stackSize++] = node.left;
                stack[stackSize++] = node.right;
                continue;
            }
            for (std::uint32_t i = node.first; i < node.first + node.count; ++i) {
                if (++work > MAX_ZONE_WORK) {
                    return false;
                }
                const std::uint32_t triangleIndex = m_order[i];
                if (Intersects(bounds, Bounds(m_triangles[triangleIndex]), epsilon)
                    && !callback(triangleIndex)) {
                    return false;
                }
            }
        }
        return true;
    }

    [[nodiscard]] const std::vector<Triangle2>& Triangles() const { return m_triangles; }

private:
    std::uint32_t BuildNode(std::uint32_t first, std::uint32_t count)
    {
        TriangleNode node;
        Bounds2 centers;
        for (std::uint32_t i = first; i < first + count; ++i) {
            const Bounds2 bounds = Bounds(m_triangles[m_order[i]]);
            node.bounds.minX = (std::min)(node.bounds.minX, bounds.minX);
            node.bounds.minZ = (std::min)(node.bounds.minZ, bounds.minZ);
            node.bounds.maxX = (std::max)(node.bounds.maxX, bounds.maxX);
            node.bounds.maxZ = (std::max)(node.bounds.maxZ, bounds.maxZ);
            const double cx = (bounds.minX + bounds.maxX) * 0.5;
            const double cz = (bounds.minZ + bounds.maxZ) * 0.5;
            centers.minX = (std::min)(centers.minX, cx);
            centers.minZ = (std::min)(centers.minZ, cz);
            centers.maxX = (std::max)(centers.maxX, cx);
            centers.maxZ = (std::max)(centers.maxZ, cz);
        }
        const std::uint32_t nodeIndex = static_cast<std::uint32_t>(m_nodes.size());
        m_nodes.push_back(node);
        if (count <= 8) {
            m_nodes[nodeIndex].first = first;
            m_nodes[nodeIndex].count = count;
            return nodeIndex;
        }
        const bool splitX = centers.maxX - centers.minX >= centers.maxZ - centers.minZ;
        const std::uint32_t middle = first + count / 2;
        std::nth_element(m_order.begin() + first, m_order.begin() + middle, m_order.begin() + first + count,
            [&](std::uint32_t a, std::uint32_t b) {
                const Bounds2 boundsA = Bounds(m_triangles[a]);
                const Bounds2 boundsB = Bounds(m_triangles[b]);
                const double ca = splitX ? boundsA.minX + boundsA.maxX : boundsA.minZ + boundsA.maxZ;
                const double cb = splitX ? boundsB.minX + boundsB.maxX : boundsB.minZ + boundsB.maxZ;
                return ca < cb || (ca == cb && a < b);
            });
        const std::uint32_t left = BuildNode(first, middle - first);
        const std::uint32_t right = BuildNode(middle, first + count - middle);
        m_nodes[nodeIndex].left = left;
        m_nodes[nodeIndex].right = right;
        return nodeIndex;
    }

    std::vector<Triangle2> m_triangles;
    std::vector<std::uint32_t> m_order;
    std::vector<TriangleNode> m_nodes;
};

double PointSegmentDistance(const Point2& point, const Point2& a, const Point2& b)
{
    const double dx = b.x - a.x;
    const double dz = b.z - a.z;
    const double lengthSq = dx * dx + dz * dz;
    if (lengthSq <= 0.0) {
        return std::hypot(point.x - a.x, point.z - a.z);
    }
    const double t = (std::clamp)(((point.x - a.x) * dx + (point.z - a.z) * dz) / lengthSq,
        0.0, 1.0);
    return std::hypot(point.x - (a.x + dx * t), point.z - (a.z + dz * t));
}

bool TriangleCoversWithinRounding(const Point2& point, const Triangle2& triangle, double tolerance)
{
    bool inside = true;
    double nearest = std::numeric_limits<double>::infinity();
    for (std::size_t edge = 0; edge < 3; ++edge) {
        const Point2& a = triangle.points[edge];
        const Point2& b = triangle.points[(edge + 1) % 3];
        if (Cross(a, b, point) < 0.0) {
            inside = false;
        }
        nearest = (std::min)(nearest, PointSegmentDistance(point, a, b));
    }
    return inside || nearest <= tolerance;
}

bool ClipByIndex(ClipMode mode, std::vector<Polygon2>& fragments, const std::vector<Triangle2>& clips,
    const TriangleIndex& index, double epsilon, std::size_t& work)
{
    std::vector<Polygon2> current;
    current.swap(fragments);
    for (const Polygon2& polygon : current) {
        std::vector<std::uint32_t> candidates;
        if (!index.Query(Bounds(polygon), epsilon, [&](std::uint32_t i) { candidates.push_back(i); return true; }, work)) {
            return false;
        }
        std::sort(candidates.begin(), candidates.end());
        std::vector<Polygon2> local{polygon};
        for (const std::uint32_t clipIndex : candidates) {
            if (clipIndex >= clips.size()) {
                return false;
            }
            std::vector<Polygon2> next;
            for (const Polygon2& fragment : local) {
                std::vector<Polygon2> difference;
                Polygon2 intersection;
                if (!SubtractTriangle(fragment, clips[clipIndex], epsilon, work, difference,
                        mode == ClipMode::SPLIT ? &intersection : nullptr)) {
                    return false;
                }
                next.insert(next.end(), std::make_move_iterator(difference.begin()),
                    std::make_move_iterator(difference.end()));
                if (intersection.points.size() >= 3) {
                    next.push_back(std::move(intersection));
                }
                if (next.size() + fragments.size() > MAX_ZONE_TRIANGLES) {
                    return false;
                }
            }
            local = std::move(next);
            if (mode == ClipMode::SUBTRACT && local.empty()) {
                break;
            }
        }
        fragments.insert(fragments.end(), std::make_move_iterator(local.begin()),
            std::make_move_iterator(local.end()));
        if (fragments.size() > MAX_ZONE_TRIANGLES) {
            return false;
        }
    }
    return true;
}

bool ClipMouthCorridor(const Triangle2& triangle, const WaterZoneMouthInput& mouth,
    double epsilon, std::size_t& work, std::vector<Polygon2>& output)
{
    const auto clipDistance = [&](const Polygon2& input, double threshold, bool above,
        Polygon2& result) {
        result.points.clear();
        if (input.points.empty()) {
            return true;
        }
        result.points.reserve(input.points.size() + 1);
        const auto distance = [&](const Point2& point) {
            return (point.x - mouth.endpoint.x) * mouth.inwardDirection.x
                + (point.z - mouth.endpoint.z) * mouth.inwardDirection.y - threshold;
        };
        for (std::size_t i = 0; i < input.points.size(); ++i) {
            if (++work > MAX_ZONE_WORK) {
                return false;
            }
            const Point2& current = input.points[i];
            const Point2& next = input.points[(i + 1) % input.points.size()];
            const double a = distance(current);
            const double b = distance(next);
            const bool currentInside = above ? a >= 0.0 : a <= 0.0;
            const bool nextInside = above ? b >= 0.0 : b <= 0.0;
            if (currentInside) {
                result.points.push_back(current);
            }
            if (currentInside != nextInside) {
                const double denominator = a - b;
                if (std::isfinite(denominator) && std::abs(denominator) > 1.0e-20) {
                    const double t = (std::clamp)(a / denominator, 0.0, 1.0);
                    result.points.push_back({current.x + (next.x - current.x) * t,
                        current.z + (next.z - current.z) * t, true});
                }
            }
        }
        CleanPolygon(result, epsilon);
        return true;
    };
    Polygon2 polygon{{triangle.points[0], triangle.points[1], triangle.points[2]}};
    Polygon2 clipped;
    if (!clipDistance(polygon, 0.0, true, clipped)) {
        return false;
    }
    Polygon2 bounded;
    if (!clipDistance(clipped, mouth.blendLength, false, bounded)) {
        return false;
    }
    if (bounded.points.size() >= 3) {
        const double area = SignedArea(bounded.points);
        if (!std::isfinite(area)) {
            return false;
        }
        if (area != 0.0) {
            output.push_back(std::move(bounded));
        }
    }
    return true;
}

bool MakeFootprintTriangle(const WaterSplineSnapshot& geometry, const WaterSplineTriangle& triangle,
    Triangle2& out, double areaEpsilon)
{
    for (std::size_t i = 0; i < 3; ++i) {
        if (triangle.indices[i] >= geometry.vertices.size()) {
            return false;
        }
        const auto& position = geometry.vertices[triangle.indices[i]].worldPosition;
        if (!math::IsFinite(position)) {
            return false;
        }
        out.points[i] = {position.x, position.z};
    }
    return NormalizeTriangle(out, areaEpsilon);
}

const std::vector<WaterSplineTriangle>& FootprintTriangles(const WaterSplineSnapshot& geometry)
{
    return geometry.footprintTriangles.empty() ? geometry.triangles : geometry.footprintTriangles;
}

struct PointKey {
    std::uint32_t x = 0;
    std::uint32_t z = 0;
    bool operator<(const PointKey& other) const
    {
        return x < other.x || (x == other.x && z < other.z);
    }
};

class PointPool {
public:
    /// @brief 共有出力メッシュと同じ単精度で頂点を格納する。
    /// @note 異なる設定頂点が同じ位置に丸められた場合は失敗とする。出力で識別できない同一点への統合はクリッピングで生成した交点に限る。
    bool Insert(const Point2& point, double mergeTolerance, std::uint32_t& out)
    {
        if (!std::isfinite(point.x) || !std::isfinite(point.z)) {
            return false;
        }
        float x = static_cast<float>(point.x);
        float z = static_cast<float>(point.z);
        if (!std::isfinite(x) || !std::isfinite(z)) {
            return false;
        }
        if (x == 0.0f) {
            x = 0.0f;
        }
        if (z == 0.0f) {
            z = 0.0f;
        }
        const PointKey key{std::bit_cast<std::uint32_t>(x), std::bit_cast<std::uint32_t>(z)};
        if (const auto it = m_lookup.find(key); it != m_lookup.end()) {
            const std::uint32_t index = it->second;
            const Point2& existing = m_exactPoints[index];
            const double distance = std::hypot(existing.x - point.x, existing.z - point.z);
            const bool mayCanonicalizeIntersection = FloatRoundoffEquivalent(existing, point)
                && (point.generatedIntersection || !m_hasAuthoredPoint[index]);
            if (distance > mergeTolerance) {
                if (!mayCanonicalizeIntersection) {
                    m_precisionCollision = true;
                    return false;
                }
            }
            if (mayCanonicalizeIntersection) {
                m_roundoffAliased[index] = true;
            }
            if (!point.generatedIntersection && !m_hasAuthoredPoint[index]) {
                m_exactPoints[index] = point;
                m_hasAuthoredPoint[index] = true;
            }
            out = index;
            return true;
        }
        if (m_points.size() >= MAX_ZONE_VERTICES) {
            return false;
        }
        out = static_cast<std::uint32_t>(m_points.size());
        m_points.push_back({x, z});
        m_exactPoints.push_back(point);
        m_hasAuthoredPoint.push_back(!point.generatedIntersection);
        m_roundoffAliased.push_back(false);
        m_lookup.emplace(key, out);
        return true;
    }

    [[nodiscard]] const std::vector<Point2>& Points() const { return m_points; }
    [[nodiscard]] const std::vector<Point2>& ExactPoints() const { return m_exactPoints; }
    [[nodiscard]] bool HasPrecisionCollision() const { return m_precisionCollision; }
    [[nodiscard]] bool WasRoundoffAliased(std::uint32_t index) const
    {
        return index < m_roundoffAliased.size() && m_roundoffAliased[index];
    }
    void MarkPrecisionCollision() { m_precisionCollision = true; }

private:
    std::vector<Point2> m_points;
    std::vector<Point2> m_exactPoints;
    std::vector<bool> m_hasAuthoredPoint;
    std::vector<bool> m_roundoffAliased;
    std::map<PointKey, std::uint32_t> m_lookup;
    bool m_precisionCollision = false;
};

/// @brief 扇状に分けた三角形の扱い。
enum class FanTriangle {
    SKIP, ///< 最終メッシュで面積を持たないので出力しない。
    EMIT, ///< 出力する。
    FAIL, ///< 精度の衝突として失敗にする。
};

/// @brief 扇状の三角形 (indices[0], indices[i], indices[i + 1]) を出力してよいかを判定する。
/// @note 精度の衝突を見つけたら点プールへ記録して FAIL を返す。
FanTriangle ClassifyFanTriangle(const std::vector<std::uint32_t>& indices, const std::vector<Point2>& inputPoints,
    std::size_t i, PointPool& pool, double epsilon, bool mergeGeneratedSlivers)
{
    const auto& points = pool.Points();
    const Point2& a = points[indices[0]];
    const Point2& b = points[indices[i]];
    const Point2& c = points[indices[i + 1]];
    const double inputArea = Cross(inputPoints[0], inputPoints[i], inputPoints[i + 1]);
    const double exactArea = Cross(pool.ExactPoints()[indices[0]],
        pool.ExactPoints()[indices[i]], pool.ExactPoints()[indices[i + 1]]);
    if (inputArea == 0.0) {
        return FanTriangle::SKIP;
    }
    const double emittedArea = Cross(a, b, c);
    const bool generatedTriangle = inputPoints[0].generatedIntersection || inputPoints[i].generatedIntersection
        || inputPoints[i + 1].generatedIntersection;
    // クリッピング後の細片が最終メッシュで正の面積を持たなければ、描画領域には寄与しない。
    if (mergeGeneratedSlivers && generatedTriangle && emittedArea <= epsilon * epsilon) {
        return FanTriangle::SKIP;
    }
    if (exactArea == 0.0) {
        const bool repeatedIndex = indices[0] == indices[i] || indices[i] == indices[i + 1]
            || indices[i + 1] == indices[0];
        const bool roundoffIntersectionCollapse = repeatedIndex
            && (pool.WasRoundoffAliased(indices[0]) || pool.WasRoundoffAliased(indices[i])
                || pool.WasRoundoffAliased(indices[i + 1]))
            && generatedTriangle;
        if (roundoffIntersectionCollapse) {
            return FanTriangle::SKIP;
        }
        pool.MarkPrecisionCollision();
        return FanTriangle::FAIL;
    }
    if (std::abs(exactArea) <= epsilon * epsilon || std::abs(emittedArea) <= epsilon * epsilon) {
        pool.MarkPrecisionCollision();
        return FanTriangle::FAIL;
    }
    return FanTriangle::EMIT;
}

/// @brief クリッピング後の多角形を、一貫した頂点の巻き順で共有メッシュに三角形として追加する。
/// @note 生成した交点の細片の退化を許すのは正規化後のインデックスが重複するときだけ。元の非ゼロ面積の三角形の退化は精度不足とする。
bool AddPolygonTriangles(const Polygon2& polygon, PointPool& pool, double epsilon,
    std::vector<std::array<std::uint32_t, 3>>& output, bool mergeGeneratedSlivers = false)
{
    if (polygon.points.size() < 3) {
        return true;
    }
    // 面積が 0 の多角形は捨て、極小の面積は精度の衝突として記録する。
    const double area = SignedArea(polygon.points);
    if (!std::isfinite(area)) {
        return false;
    }
    if (area == 0.0) {
        return true;
    }
    const bool generated = std::any_of(polygon.points.begin(), polygon.points.end(),
        [](const Point2& p) { return p.generatedIntersection; });
    if (std::abs(area) <= epsilon * epsilon) {
        if (mergeGeneratedSlivers && generated) {
            return true;
        }
        pool.MarkPrecisionCollision();
        return false;
    }
    // 頂点を共有の点プールへ登録して番号に直し、向きを反時計回りへそろえる。
    std::vector<std::uint32_t> indices;
    std::vector<Point2> inputPoints = polygon.points;
    indices.reserve(polygon.points.size());
    for (const Point2& point : polygon.points) {
        std::uint32_t index = 0;
        if (!pool.Insert(point, epsilon, index)) {
            return false;
        }
        indices.push_back(index);
    }
    if (area < 0.0) {
        std::reverse(indices.begin(), indices.end());
        std::reverse(inputPoints.begin(), inputPoints.end());
    }
    // 先頭の頂点を軸にした扇状に三角形へ分け、面積が 0 に潰れたものは精度の衝突として扱う。
    for (std::size_t i = 1; i + 1 < indices.size(); ++i) {
        const FanTriangle verdict = ClassifyFanTriangle(indices, inputPoints, i, pool, epsilon, mergeGeneratedSlivers);
        if (verdict == FanTriangle::FAIL) {
            return false;
        }
        if (verdict == FanTriangle::SKIP) {
            continue;
        }
        output.push_back({indices[0], indices[i], indices[i + 1]});
        if (output.size() > MAX_ZONE_TRIANGLES) {
            return false;
        }
    }
    return true;
}

bool AddPolygonToCoverage(const Polygon2& polygon, std::vector<Triangle2>& output)
{
    if (polygon.points.size() < 3) {
        return true;
    }
    const double area = SignedArea(polygon.points);
    if (!std::isfinite(area)) {
        return false;
    }
    if (area == 0.0) {
        return true;
    }
    const bool reverse = area < 0.0;
    for (std::size_t i = 1; i + 1 < polygon.points.size(); ++i) {
        Triangle2 triangle{{polygon.points[0], polygon.points[i], polygon.points[i + 1]}};
        if (reverse) {
            std::swap(triangle.points[1], triangle.points[2]);
        }
        const double triangleArea = Cross(triangle.points[0], triangle.points[1], triangle.points[2]);
        if (!std::isfinite(triangleArea)) {
            return false;
        }
        if (triangleArea == 0.0) {
            continue;
        }
        output.push_back(triangle);
        if (output.size() > MAX_ZONE_TRIANGLES) {
            return false;
        }
    }
    return true;
}

bool PointOnSegment(const Point2& a, const Point2& b, const Point2& point, double epsilon, double& t)
{
    const double dx = b.x - a.x;
    const double dz = b.z - a.z;
    const double lengthSq = dx * dx + dz * dz;
    if (lengthSq <= epsilon * epsilon) {
        return false;
    }
    const double area = std::abs(dx * (point.z - a.z) - dz * (point.x - a.x));
    if (area > epsilon * std::sqrt(lengthSq)) {
        return false;
    }
    t = ((point.x - a.x) * dx + (point.z - a.z) * dz) / lengthSq;
    return t > epsilon / std::sqrt(lengthSq) && t < 1.0 - epsilon / std::sqrt(lengthSq);
}

/// @brief 辺ごとに集めた、辺上に載る頂点の (辺上の位置 t, 頂点番号)。
using EdgePoints = std::array<std::vector<std::pair<double, std::uint32_t>>, 3>;

/// @brief 点プールの頂点番号を、x 座標順 (同値なら z、番号の順) に並べて返す。三角形の x の範囲の点を二分探索で絞り込むために使う。
std::vector<std::uint32_t> SortPointsByX(const PointPool& pool)
{
    std::vector<std::uint32_t> sorted(pool.Points().size());
    std::iota(sorted.begin(), sorted.end(), 0u);
    std::sort(sorted.begin(), sorted.end(), [&](std::uint32_t a, std::uint32_t b) {
        const Point2& pa = pool.ExactPoints()[a];
        const Point2& pb = pool.ExactPoints()[b];
        return pa.x < pb.x || (pa.x == pb.x && (pa.z < pb.z || (pa.z == pb.z && a < b)));
    });
    return sorted;
}

/// @brief 三角形の辺の上に載る他の頂点を、辺ごとに集める。複数の辺に載る点は精度の衝突として記録して失敗にする。
/// @return 演算予算を超えた、または精度の衝突があったときは false。
bool CollectEdgePoints(PointPool& pool, const std::vector<std::uint32_t>& sorted,
    const std::array<std::uint32_t, 3>& triangle, double epsilon, std::size_t& work, EdgePoints& edgePoints)
{
    const Point2& triangleA = pool.ExactPoints()[triangle[0]];
    const Point2& triangleB = pool.ExactPoints()[triangle[1]];
    const Point2& triangleC = pool.ExactPoints()[triangle[2]];
    const double minX = (std::min)({triangleA.x, triangleB.x, triangleC.x});
    const double maxX = (std::max)({triangleA.x, triangleB.x, triangleC.x});
    const auto lower = std::lower_bound(sorted.begin(), sorted.end(), minX - epsilon,
        [&](std::uint32_t index, double x) { return pool.ExactPoints()[index].x < x; });
    for (auto it = lower; it != sorted.end(); ++it) {
        const std::uint32_t index = *it;
        const Point2& point = pool.ExactPoints()[index];
        if (point.x > maxX + epsilon) {
            break;
        }
        if (++work > MAX_ZONE_WORK) {
            return false;
        }
        if (index == triangle[0] || index == triangle[1] || index == triangle[2]) {
            continue;
        }
        std::size_t matchedEdge = 0;
        double matchedT = 0.0;
        std::uint32_t matchCount = 0;
        for (std::size_t edge = 0; edge < 3; ++edge) {
            double t = 0.0;
            const Point2& a = pool.ExactPoints()[triangle[edge]];
            const Point2& b = pool.ExactPoints()[triangle[(edge + 1) % 3]];
            if (!PointOnSegment(a, b, point, epsilon, t)) {
                continue;
            }
            matchedEdge = edge;
            matchedT = t;
            ++matchCount;
        }
        if (matchCount > 1) {
            pool.MarkPrecisionCollision();
            return false;
        }
        if (matchCount == 1) {
            edgePoints[matchedEdge].emplace_back(matchedT, index);
        }
    }
    return true;
}

/// @brief 辺ごとに点を辺上の位置 t の順に並べ、三角形を 1 周する境界の頂点列を作る。
/// @return 辺上に載る点が 1 つでもあり、分割が必要なら true。
bool BuildBoundaryLoop(const std::array<std::uint32_t, 3>& triangle, EdgePoints& edgePoints,
    std::vector<std::uint32_t>& boundary)
{
    bool split = false;
    for (std::size_t edge = 0; edge < 3; ++edge) {
        const std::uint32_t start = triangle[edge];
        const std::uint32_t end = triangle[(edge + 1) % 3];
        if (edge == 0) {
            boundary.push_back(start);
        }
        std::sort(edgePoints[edge].begin(), edgePoints[edge].end());
        for (const auto& [t, index] : edgePoints[edge]) {
            static_cast<void>(t);
            boundary.push_back(index);
            split = true;
        }
        if (edge < 2) {
            boundary.push_back(end);
        }
    }
    return split;
}

/// @brief 三角形を、重心を加えて境界の各辺と重心を結ぶ扇状の三角形へ置き換えて triangles へ足す。
/// @return 上限を超えた、または精度の衝突があったときは false。
bool EmitCenterFan(PointPool& pool, const std::array<std::uint32_t, 3>& triangle,
    const std::vector<std::uint32_t>& boundary, double epsilon, bool mergeGeneratedSlivers,
    std::vector<std::array<std::uint32_t, 3>>& triangles)
{
    const Point2& a = pool.ExactPoints()[triangle[0]];
    const Point2& b = pool.ExactPoints()[triangle[1]];
    const Point2& c = pool.ExactPoints()[triangle[2]];
    const Point2 center{(a.x + b.x + c.x) / 3.0, (a.z + b.z + c.z) / 3.0, mergeGeneratedSlivers};
    std::uint32_t centerIndex = 0;
    if (!pool.Insert(center, epsilon, centerIndex)) {
        return false;
    }
    if (triangles.size() + boundary.size() > MAX_ZONE_TRIANGLES) {
        return false;
    }
    for (std::size_t i = 0; i < boundary.size(); ++i) {
        const std::uint32_t first = boundary[i];
        const std::uint32_t second = boundary[(i + 1) % boundary.size()];
        const double area = Cross(center, pool.ExactPoints()[first], pool.ExactPoints()[second]);
        if (area == 0.0) {
            continue;
        }
        if (mergeGeneratedSlivers && Cross(pool.Points()[centerIndex], pool.Points()[first],
                pool.Points()[second]) <= epsilon * epsilon) {
            continue;
        }
        if (std::abs(area) <= epsilon * epsilon) {
            pool.MarkPrecisionCollision();
            return false;
        }
        triangles.push_back({centerIndex, first, second});
    }
    return triangles.size() <= MAX_ZONE_TRIANGLES;
}

bool SplitTJunctions(PointPool& pool, std::vector<std::array<std::uint32_t, 3>>& triangles,
    double epsilon, std::size_t& work, bool mergeGeneratedSlivers = false)
{
    const std::vector<std::uint32_t> sorted = SortPointsByX(pool);
    // T 字接合を解消する。他の三角形の頂点が辺の上に載っている三角形は、載っている点で分割する。
    const std::vector<std::array<std::uint32_t, 3>> source = triangles;
    triangles.clear();
    triangles.reserve(source.size());
    for (const auto& triangle : source) {
        EdgePoints edgePoints;
        if (!CollectEdgePoints(pool, sorted, triangle, epsilon, work, edgePoints)) {
            return false;
        }
        std::vector<std::uint32_t> boundary;
        // 分割が要らない三角形はそのまま残す。
        if (!BuildBoundaryLoop(triangle, edgePoints, boundary)) {
            triangles.push_back(triangle);
            continue;
        }
        if (!EmitCenterFan(pool, triangle, boundary, epsilon, mergeGeneratedSlivers, triangles)) {
            return false;
        }
    }
    return !triangles.empty();
}

math::Vector3 ToOwnerLocal(const Point2& point, float baseHeightOffset, const Transform& transform)
{
    const math::Vector3 relative{static_cast<float>(point.x) - transform.worldPosition.x,
        baseHeightOffset, static_cast<float>(point.z) - transform.worldPosition.z};
    const math::Vector3 rotated = transform.worldRotation.Inverse() * relative;
    return {rotated.x / transform.worldScale.x, rotated.y / transform.worldScale.y,
        rotated.z / transform.worldScale.z};
}

bool PreferredSource(std::size_t a, std::size_t b, std::span<const WaterZoneSource> sources)
{
    return sources[a].priority > sources[b].priority
        || (sources[a].priority == sources[b].priority && a < b);
}

/// @note 元の平面領域の三角形から単精度丸め誤差の半径以内にある出力点だけを解決する。
WaterSplineSample SampleRoundedFootprint(const WaterSplineSnapshot& geometry,
    const WaterSplineTriangle& triangle, const Point2& point)
{
    const auto& a = geometry.vertices[triangle.indices[0]];
    const auto& b = geometry.vertices[triangle.indices[1]];
    const auto& c = geometry.vertices[triangle.indices[2]];
    const Point2 pa{a.worldPosition.x, a.worldPosition.z};
    const Point2 pb{b.worldPosition.x, b.worldPosition.z};
    const Point2 pc{c.worldPosition.x, c.worldPosition.z};
    const double area = Cross(pa, pb, pc);
    const double u = (std::max)(0.0, Cross(point, pb, pc) / area);
    const double v = (std::max)(0.0, Cross(pa, point, pc) / area);
    const double w = (std::max)(0.0, Cross(pa, pb, point) / area);
    const double sum = u + v + w;
    const auto interpolate = [&](float x, float y, float z) {
        return static_cast<float>((u * x + v * y + w * z) / sum);
    };
    WaterSplineSample result;
    result.baseHeightOffset = interpolate(a.baseHeightOffset, b.baseHeightOffset, c.baseHeightOffset);
    result.baseHeight = geometry.worldBaseY + result.baseHeightOffset;
    result.depth = interpolate(a.depth, b.depth, c.depth);
    result.worldVelocity = {
        interpolate(a.worldVelocity.x, b.worldVelocity.x, c.worldVelocity.x),
        interpolate(a.worldVelocity.y, b.worldVelocity.y, c.worldVelocity.y),
        interpolate(a.worldVelocity.z, b.worldVelocity.z, c.worldVelocity.z)};
    result.riverDistance = interpolate(a.riverDistance, b.riverDistance, c.riverDistance);
    result.horizonMaterialWeight = interpolate(a.horizonMaterialWeight, b.horizonMaterialWeight,
        c.horizonMaterialWeight);
    result.baseHeightGradient = triangle.baseHeightGradient;
    return result;
}

/// @brief 境界辺の検査で、辺 1 本が接する三角形の数と先頭 3 枚の番号。
struct EdgeUse {
    std::uint32_t count = 0; ///< 辺を使う三角形の数。
    std::array<std::uint32_t, 3> incidentTriangles{}; ///< 辺を使う三角形の番号 (先頭 3 枚まで)。
};

/// @brief 辺に接する三角形 1 枚の頂点の添字と座標 (単精度・厳密) をログへ出す。
void LogIncidentTriangle(std::uint32_t triangleIndex, const WaterSplineTriangle& triangle,
    const std::vector<WaterSplineVertex>& vertices, const std::vector<Point2>& exactPoints, double epsilon)
{
    const std::uint32_t i0 = triangle.indices[0];
    const std::uint32_t i1 = triangle.indices[1];
    const std::uint32_t i2 = triangle.indices[2];
    if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size()) {
        FBZZ_LOG_ERROR("WaterZone topology: incident triangle %u has invalid vertices (%u,%u,%u).",
            triangleIndex, i0, i1, i2);
        return;
    }
    const math::Vector3& p0 = vertices[i0].worldPosition;
    const math::Vector3& p1 = vertices[i1].worldPosition;
    const math::Vector3& p2 = vertices[i2].worldPosition;
    const double area = Cross({p0.x, p0.z}, {p1.x, p1.z}, {p2.x, p2.z});
    if (i0 >= exactPoints.size() || i1 >= exactPoints.size() || i2 >= exactPoints.size()) {
        FBZZ_LOG_ERROR("WaterZone topology: incident triangle %u has no exact-position record for vertices (%u,%u,%u).",
            triangleIndex, i0, i1, i2);
        return;
    }
    const Point2& q0 = exactPoints[i0];
    const Point2& q1 = exactPoints[i1];
    const Point2& q2 = exactPoints[i2];
    const double exactArea = Cross(q0, q1, q2);
    FBZZ_LOG_ERROR("WaterZone topology: incident triangle %u vertices=(%u,%u,%u), float xy=(%.9g,%.9g)(%.9g,%.9g)(%.9g,%.9g), floatArea=%.9g, exact xy=(%.17g,%.17g)(%.17g,%.17g)(%.17g,%.17g), exactArea=%.17g, epsilon=%.17g, epsilonSquared=%.17g.",
        triangleIndex, i0, i1, i2, p0.x, p0.z, p1.x, p1.z, p2.x, p2.z, area,
        q0.x, q0.z, q1.x, q1.z, q2.x, q2.z, exactArea, epsilon, epsilon * epsilon);
}

/// @brief 位相が壊れた辺の診断をログへ出す。端点と、辺に接する三角形ごとの頂点を記録する。
void LogBrokenEdge(const std::pair<std::uint32_t, std::uint32_t>& edge, const EdgeUse& use,
    const std::vector<WaterSplineTriangle>& triangles, const std::vector<WaterSplineVertex>& vertices,
    const std::vector<Point2>& exactPoints, double epsilon)
{
    if (edge.first >= vertices.size() || edge.second >= vertices.size()) {
        FBZZ_LOG_ERROR("WaterZone topology: edge (%u,%u) has incidence %u and invalid vertex indices (vertexCount=%zu).",
            edge.first, edge.second, use.count, vertices.size());
        return;
    }
    const math::Vector3& a = vertices[edge.first].worldPosition;
    const math::Vector3& b = vertices[edge.second].worldPosition;
    if (edge.first >= exactPoints.size() || edge.second >= exactPoints.size()) {
        FBZZ_LOG_ERROR("WaterZone topology: edge (%u,%u) has no matching exact-position record (exactPointCount=%zu).",
            edge.first, edge.second, exactPoints.size());
        return;
    }
    const Point2& exactA = exactPoints[edge.first];
    const Point2& exactB = exactPoints[edge.second];
    FBZZ_LOG_ERROR("WaterZone topology: edge (%u,%u) has incidence %u; float endpoints=(%.9g,%.9g)-(%.9g,%.9g), exact endpoints=(%.17g,%.17g)-(%.17g,%.17g), epsilon=%.17g, epsilonSquared=%.17g.",
        edge.first, edge.second, use.count, a.x, a.z, b.x, b.z,
        exactA.x, exactA.z, exactB.x, exactB.z, epsilon, epsilon * epsilon);
    const std::uint32_t incidentCount = (std::min)(use.count,
        static_cast<std::uint32_t>(use.incidentTriangles.size()));
    for (std::uint32_t i = 0; i < incidentCount; ++i) {
        const std::uint32_t triangleIndex = use.incidentTriangles[i];
        LogIncidentTriangle(triangleIndex, triangles[triangleIndex], vertices, exactPoints, epsilon);
    }
}

bool BuildBoundaryEdges(const std::vector<WaterSplineTriangle>& triangles,
    const std::vector<WaterSplineVertex>& vertices,
    const std::vector<Point2>& exactPoints, double epsilon,
    std::vector<std::array<std::uint32_t, 2>>& output)
{
    // 各辺が何枚の三角形に使われているかを数える。向きを揃えるため、頂点番号は小さい方を先にして辺を識別する。
    std::map<std::pair<std::uint32_t, std::uint32_t>, EdgeUse> counts;
    for (std::uint32_t triangleIndex = 0; triangleIndex < triangles.size(); ++triangleIndex) {
        const auto& triangle = triangles[triangleIndex];
        for (std::size_t edge = 0; edge < 3; ++edge) {
            const std::uint32_t a = triangle.indices[edge];
            const std::uint32_t b = triangle.indices[(edge + 1) % 3];
            const auto key = std::minmax(a, b);
            EdgeUse& use = counts[{key.first, key.second}];
            if (use.count < use.incidentTriangles.size()) {
                use.incidentTriangles[use.count] = triangleIndex;
            }
            ++use.count;
        }
    }
    // 1 枚だけの辺が境界辺。2 枚は内部の辺。3 枚以上や頂点の不整合は位相の異常として、診断を出力して失敗にする。
    output.clear();
    for (const auto& [edge, use] : counts) {
        if (use.count == 1) {
            output.push_back({edge.first, edge.second});
            continue;
        }
        if (use.count == 2) {
            continue;
        }
        LogBrokenEdge(edge, use, triangles, vertices, exactPoints, epsilon);
        return false;
    }
    if (output.empty()) {
        FBZZ_LOG_ERROR("WaterZone topology: no boundary edges for %zu triangles and %zu vertices.",
            triangles.size(), vertices.size());
        return false;
    }
    return true;
}

}

namespace {
/// @brief メッシュの三角形を XZ 平面の三角形へ変換して triangles へ足す。退化した三角形があれば false。
bool CollectFootprintTriangles(const WaterSplineSnapshot& mesh, std::vector<Triangle2>& triangles)
{
    for (const auto& triangle : mesh.triangles) {
        Triangle2 converted;
        if (!MakeFootprintTriangle(mesh, triangle, converted, 1.0e-16)) {
            return false;
        }
        triangles.push_back(converted);
    }
    return true;
}

/// @brief 湖の三角形の重心座標で、新しい頂点の高さ・水深・流速を補間する。
struct LakeVertexSampler {
    const WaterSplineSnapshot& lake; ///< 補間元の湖。
    const std::vector<Triangle2>& source; ///< 湖の三角形 (XZ 平面)。
    const TriangleIndex& sourceIndex; ///< 湖の三角形の索引。
    const Transform& transform; ///< 所有元の姿勢。
    double epsilon; ///< 許容誤差。

    /// @brief 点を覆う湖の三角形を探し、その三角形から頂点を補間する。覆う三角形が無ければ false。
    bool Sample(const Point2& exact, const Point2& emitted, std::size_t& work, WaterSplineVertex& vertex) const
    {
        const Bounds2 bounds{exact.x, exact.z, exact.x, exact.z};
        bool sampled = false;
        const bool completed = sourceIndex.Query(bounds, epsilon, [&](std::uint32_t id) {
            if (sampled || !TriangleCoversWithinRounding(exact, source[id], epsilon)) {
                return true;
            }
            Interpolate(id, exact, emitted, vertex);
            sampled = true;
            return true;
        }, work);
        return completed && sampled;
    }

    /// @brief 湖の三角形 id の 3 頂点から、重心座標で頂点の属性と位置を補間する。
    void Interpolate(std::uint32_t id, const Point2& exact, const Point2& emitted, WaterSplineVertex& vertex) const
    {
        const auto& ids = lake.triangles[id].indices;
        const auto& a = lake.vertices[ids[0]];
        const auto& b = lake.vertices[ids[1]];
        const auto& c = lake.vertices[ids[2]];
        const Point2 pa{a.worldPosition.x, a.worldPosition.z};
        const Point2 pb{b.worldPosition.x, b.worldPosition.z};
        const Point2 pc{c.worldPosition.x, c.worldPosition.z};
        const double area = Cross(pa, pb, pc);
        const double wa = Cross(exact, pb, pc) / area;
        const double wb = Cross(pa, exact, pc) / area;
        const double wc = 1.0 - wa - wb;
        vertex.baseHeightOffset = static_cast<float>(wa * a.baseHeightOffset + wb * b.baseHeightOffset + wc * c.baseHeightOffset);
        vertex.depth = static_cast<float>(std::clamp(wa * a.depth + wb * b.depth + wc * c.depth,
            0.0, static_cast<double>(lake.maximumDepth)));
        vertex.worldVelocity = a.worldVelocity * static_cast<float>(wa)
            + b.worldVelocity * static_cast<float>(wb) + c.worldVelocity * static_cast<float>(wc);
        vertex.worldPosition = {static_cast<float>(emitted.x), lake.worldBaseY + vertex.baseHeightOffset,
            static_cast<float>(emitted.z)};
        vertex.localPosition = ToOwnerLocal(emitted, vertex.baseHeightOffset, transform);
    }
};
}

bool SubtractLakeIslands(WaterSplineSnapshot& lake, std::span<const WaterSplineSnapshot> islands,
    const Transform& transform)
{
    // 湖の三角形と島の三角形を取り出し、それぞれ空間索引を作る。
    std::vector<Triangle2> source, clips;
    if (!CollectFootprintTriangles(lake, source)) {
        return false;
    }
    for (const auto& island : islands) {
        if (!CollectFootprintTriangles(island, clips)) {
            return false;
        }
    }
    TriangleIndex sourceIndex, clipIndex;
    if (!sourceIndex.Build(source) || !clipIndex.Build(clips)) {
        return false;
    }
    // 座標の大きさに応じた許容誤差を決める。
    const double coordinateScale = (std::max)({1.0, std::abs(static_cast<double>(lake.worldBoundsMin.x)),
        std::abs(static_cast<double>(lake.worldBoundsMax.x)), std::abs(static_cast<double>(lake.worldBoundsMin.z)),
        std::abs(static_cast<double>(lake.worldBoundsMax.z))});
    const double epsilon = (std::max)(1.0e-12, coordinateScale * std::numeric_limits<double>::epsilon() * 64.0);
    PointPool pool;
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::size_t work = 0;
    // 湖の三角形ごとに島の三角形を差し引き、残った断片を三角形へ分けて点プールへ登録する。
    for (const auto& triangle : source) {
        std::vector<Polygon2> fragments{{{triangle.points[0], triangle.points[1], triangle.points[2]}}};
        if (!ClipByIndex(ClipMode::SUBTRACT, fragments, clipIndex.Triangles(), clipIndex, epsilon, work)) {
            return false;
        }
        for (const auto& fragment : fragments) {
            if (!AddPolygonTriangles(fragment, pool, epsilon, triangles)) {
                return false;
            }
        }
    }
    // T 字接合を解消し、頂点数の上限を確かめる。
    if (!SplitTJunctions(pool, triangles, epsilon, work)
        || pool.Points().size() + lake.vertices.size() > WATER_SPLINE_MAX_VERTICES) {
        return false;
    }
    // 新しい頂点ごとに、元の湖の三角形の重心座標で水深・流速・高さを補間する。
    const LakeVertexSampler sampler{lake, source, sourceIndex, transform, epsilon};
    std::vector<WaterSplineVertex> vertices;
    vertices.reserve(pool.Points().size());
    for (std::size_t i = 0; i < pool.Points().size(); ++i) {
        WaterSplineVertex vertex;
        if (!sampler.Sample(pool.ExactPoints()[i], pool.Points()[i], work, vertex)) {
            return false;
        }
        vertices.push_back(vertex);
    }
    // 新しい頂点と三角形を湖へ追加する。三角形の頂点番号は既存の頂点数だけずらす。
    const auto offset = static_cast<std::uint32_t>(lake.vertices.size());
    lake.vertices.insert(lake.vertices.end(), vertices.begin(), vertices.end());
    lake.triangles.clear();
    for (auto indices : triangles) {
        for (auto& index : indices) {
            index += offset;
        }
        lake.triangles.push_back({indices});
    }
    return true;
}

namespace {
/// @brief 1 点について各ソースの水面サンプルを集めた結果と、問い合わせの丸め誤差の範囲。
struct PointSamples {
    std::array<WaterSplineSample, MAX_ZONE_SOURCES> samples{}; ///< ソースごとのサンプル。
    std::array<bool, MAX_ZONE_SOURCES> hasSample{}; ///< ソースが点を覆い、サンプルが有効か。
    std::size_t normalWinner = 0; ///< 優先順位で選ばれたソースの添字。
    Point2 query; ///< 単精度へ丸めた問い合わせ点。
    double roundingRadius = 0.0; ///< 単精度丸め誤差を覆う半径。
    Bounds2 queryBounds; ///< 問い合わせ点を丸め誤差の半径で広げた範囲。
};

/// @brief 点が入る河口の帯と、その重み。
struct SelectedMouth {
    const MouthGeometry* mouth = nullptr; ///< 選ばれた河口。無ければ nullptr。
    double weight = 0.0; ///< 河口でのブレンドの重み (smoothstep)。
    std::size_t river = 0; ///< 河口を持つ川のソースの添字。
};

/// @brief 水域ゾーンの構築で、段階をまたいで持ち回る入力・中間結果・失敗理由をまとめる。
class ZoneBuilder {
public:
    ZoneBuilder(std::span<const WaterZoneSource> sources, std::span<const WaterZoneMouthInput> mouths,
        const Transform& ownerTransform, const WaterZoneBuildOptions& options, std::string& diagnostic)
        : m_sources(sources)
        , m_mouths(mouths)
        , m_owner(ownerTransform)
        , m_options(options)
        , m_diagnostic(diagnostic)
    {
        m_followsRiver = !mouths.empty() && std::all_of(mouths.begin(), mouths.end(),
            [](const WaterZoneMouthInput& mouth) { return mouth.riverEndpointDistance >= 0.0f; });
    }

    /// @brief 入力を検査し、和集合・河口属性・境界辺を順に作って out へ確定する。
    bool Build(WaterZoneSnapshot& out)
    {
        if (!ValidateInputs() || !CollectSourceTriangles() || !BuildSourceIndices()
            || !BuildMouthGeometries() || !CheckMouthOverlaps() || !BuildUnion()
            || !EmitGeometry() || !RefineGeometry() || !ApplyVertexAttributes()
            || !CompleteSnapshot()) {
            return false;
        }
        out = std::move(m_built);
        m_diagnostic.clear();
        return true;
    }

private:
    /// @brief 失敗理由を記録して false を返す。
    bool Fail(const char* reason)
    {
        m_diagnostic = reason;
        return false;
    }

    /// @brief 入力の個数・水深の上限・所有元の姿勢を検査する。
    bool ValidateInputs()
    {
        if (m_sources.empty() || m_sources.size() > MAX_ZONE_SOURCES) {
            return Fail("source count is outside the Zone limit");
        }
        if (m_mouths.size() > MAX_ZONE_MOUTHS) {
            return Fail("river mouth count exceeds the Zone limit");
        }
        if (!std::isfinite(m_options.maximumWaterDepth) || m_options.maximumWaterDepth < 0.0f
            || !std::isfinite(m_options.maximumWorldCellSize) || m_options.maximumWorldCellSize <= 0.0f) {
            return Fail("Zone depth or cell size is invalid");
        }
        if (!IsSupportedOwnerTransform(m_owner)) {
            return Fail("owner transform is unsupported");
        }
        return true;
    }

    /// @brief 水面が水平で、拡縮が縮退していない所有元の姿勢かを判定する。XZ 平面で合成するための前提。
    static bool IsSupportedOwnerTransform(const Transform& transform)
    {
        const auto ownerUp = transform.worldRotation * math::Vector3::UP;
        const double ownerRotationLength = transform.worldRotation.Length();
        if (!math::IsFinite(transform.worldPosition) || !math::IsFinite(transform.worldScale)) {
            return false;
        }
        const bool horizontalSurface = math::IsFinite(ownerUp) && std::abs(ownerUp.x) <= 0.00001f
            && std::abs(ownerUp.z) <= 0.00001f && std::abs(std::abs(ownerUp.y) - 1.0f) <= 0.00001f;
        if (!horizontalSurface || !std::isfinite(ownerRotationLength) || std::abs(ownerRotationLength - 1.0) > 0.001) {
            return false;
        }
        const auto& scale = transform.worldScale;
        return !(std::abs(scale.x) < 0.0001f || std::abs(scale.y) < 0.0001f || std::abs(scale.z) < 0.0001f);
    }

    /// @brief 各ソースの三角形を XZ 平面へ展開し、上限を確かめながら全体の範囲と許容誤差を求める。
    bool CollectSourceTriangles()
    {
        std::size_t sourceTriangleCount = 0;
        std::size_t sourceVertexCount = 0;
        m_sourceTriangles.resize(m_sources.size());
        Bounds2 sourceBounds;
        for (std::size_t sourceIndex = 0; sourceIndex < m_sources.size(); ++sourceIndex) {
            const auto& geometry = m_sources[sourceIndex].geometry;
            if (!geometry || geometry->vertices.empty() || geometry->triangles.empty()) {
                return Fail("a Zone source has no valid geometry snapshot");
            }
            const auto& footprint = FootprintTriangles(*geometry);
            sourceTriangleCount += footprint.size();
            sourceVertexCount += geometry->vertices.size();
            if (sourceTriangleCount > MAX_ZONE_TRIANGLES || sourceVertexCount > MAX_ZONE_VERTICES * 4) {
                return Fail("source geometry exceeds the bounded Zone input budget");
            }
            m_sourceTriangles[sourceIndex].reserve(footprint.size());
            for (const auto& triangle : footprint) {
                Triangle2 converted;
                if (!MakeFootprintTriangle(*geometry, triangle, converted, 1.0e-16)) {
                    return Fail("a Zone source contains invalid footprint triangles");
                }
                ExpandBounds(sourceBounds, converted);
                m_sourceTriangles[sourceIndex].push_back(converted);
            }
        }
        m_epsilon = ToleranceForBounds(sourceBounds);
        return true;
    }

    /// @brief 三角形の頂点が入るように範囲を広げる。
    static void ExpandBounds(Bounds2& bounds, const Triangle2& triangle)
    {
        for (const auto& point : triangle.points) {
            bounds.minX = (std::min)(bounds.minX, point.x);
            bounds.minZ = (std::min)(bounds.minZ, point.z);
            bounds.maxX = (std::max)(bounds.maxX, point.x);
            bounds.maxZ = (std::max)(bounds.maxZ, point.z);
        }
    }

    /// @brief 座標の大きさに応じた許容誤差 epsilon を決める。
    static double ToleranceForBounds(const Bounds2& bounds)
    {
        const double extentScale = (std::max)(bounds.maxX - bounds.minX, bounds.maxZ - bounds.minZ);
        const double coordinateScale = (std::max)({std::abs(bounds.minX), std::abs(bounds.minZ),
            std::abs(bounds.maxX), std::abs(bounds.maxZ), extentScale});
        return (std::max)(1.0e-12, coordinateScale * std::numeric_limits<double>::epsilon() * 64.0);
    }

    /// @brief ソースごとの三角形索引を作る。
    bool BuildSourceIndices()
    {
        m_sourceIndices = std::vector<TriangleIndex>(m_sources.size());
        for (std::size_t sourceIndex = 0; sourceIndex < m_sources.size(); ++sourceIndex) {
            if (!m_sourceIndices[sourceIndex].Build(m_sourceTriangles[sourceIndex])) {
                return Fail("source geometry index exceeds its bounded budget");
            }
        }
        return true;
    }

    /// @brief 河口の入力が有効か (添字・有限性・向きの正規化) を確かめる。
    bool ValidateMouth(const WaterZoneMouthInput& mouth)
    {
        // 配列を引く前に、別の有効な水域を接続していることを確認する。
        const bool validSourcePair = mouth.sourceIndex != 0 && mouth.sourceIndex < m_sources.size()
            && mouth.receiverIndex < m_sources.size() && mouth.receiverIndex != mouth.sourceIndex;
        if (!validSourcePair || m_sourceMouthCount[mouth.sourceIndex] >= 2) {
            return Fail("a river mouth reference or blend length is invalid or ambiguous");
        }
        if (!math::IsFinite(mouth.endpoint) || !math::IsFinite(mouth.inwardDirection)
            || !std::isfinite(mouth.blendLength) || mouth.blendLength <= 0.0f) {
            return Fail("a river mouth reference or blend length is invalid or ambiguous");
        }
        const double directionLength = std::hypot(static_cast<double>(mouth.inwardDirection.x),
            static_cast<double>(mouth.inwardDirection.y));
        if (!std::isfinite(directionLength) || directionLength < 0.999 || directionLength > 1.001) {
            return Fail("a river mouth inward direction is not normalized");
        }
        return true;
    }

    /// @brief 河口 1 つの帯状領域を、川の三角形を切り抜いて作る。
    bool BuildMouthGeometry(const WaterZoneMouthInput& mouth, MouthGeometry& built)
    {
        WaterSplineSample endpointSample;
        if (!TrySampleWaterSpline(*m_sources[mouth.receiverIndex].geometry, mouth.endpoint.x, mouth.endpoint.z, endpointSample)) {
            return Fail("a river mouth endpoint is outside the receiver footprint");
        }
        built.input = mouth;
        built.receiverEndpoint = endpointSample;
        for (const Triangle2& riverTriangle : m_sourceTriangles[mouth.sourceIndex]) {
            std::vector<Polygon2> clipped;
            if (!ClipMouthCorridor(riverTriangle, mouth, m_epsilon, m_work, clipped)) {
                return Fail("river mouth clipping exceeded its operation budget");
            }
            for (const Polygon2& polygon : clipped) {
                if (!AddPolygonToCoverage(polygon, built.corridor)) {
                    return Fail("river mouth geometry exceeds its bounded triangle budget");
                }
            }
        }
        if (built.corridor.empty()) {
            return Fail("a river mouth corridor does not intersect its river");
        }
        return true;
    }

    /// @brief 河口の形状を作り、受け側のソースと河口数を数える。
    bool BuildMouthGeometries()
    {
        m_mouthGeometry.reserve(m_mouths.size());
        m_sourceMouthCount.assign(m_sources.size(), 0);
        for (const auto& mouth : m_mouths) {
            MouthGeometry built;
            if (!ValidateMouth(mouth) || !BuildMouthGeometry(mouth, built)) {
                return false;
            }
            ++m_sourceMouthCount[mouth.sourceIndex];
            m_isMouthReceiver[mouth.receiverIndex] = true;
            m_mouthGeometry.push_back(std::move(built));
        }
        return true;
    }

    /// @brief 三角形が既に集めた河口の三角形 other と面積のある重なりを持つかを調べ、重なれば overlaps を立てる。
    /// @return 演算予算を超えた、または重なりが見つかったときは false。
    bool MouthTriangleOverlapStep(const Triangle2& triangle, const Triangle2& other, bool& overlaps)
    {
        Polygon2 intersection{{triangle.points[0], triangle.points[1], triangle.points[2]}};
        Polygon2 clipped;
        for (std::size_t edge = 0; edge < 3 && intersection.points.size() >= 3; ++edge) {
            const HalfPlane plane{other.points[edge], other.points[(edge + 1) % 3], 1.0};
            if (!ClipHalfPlane(intersection, plane, true, m_epsilon, m_work, clipped)) {
                return false;
            }
            intersection = std::move(clipped);
        }
        if (intersection.points.size() >= 3) {
            const double overlapArea = SignedArea(intersection.points);
            if (!std::isfinite(overlapArea)) {
                return false;
            }
            if (overlapArea != 0.0) {
                overlaps = true;
            }
        }
        return !overlaps;
    }

    /// @brief 河口どうしの帯が曖昧に重ならないことを確かめ、全河口の三角形を集めて分割用の索引にする。
    bool CheckMouthOverlaps()
    {
        for (std::size_t mouthIndex = 0; mouthIndex < m_mouthGeometry.size(); ++mouthIndex) {
            TriangleIndex previousMouths;
            if (!previousMouths.Build(m_allMouthTriangles)) {
                return Fail("river mouth index exceeds its budget");
            }
            for (const Triangle2& triangle : m_mouthGeometry[mouthIndex].corridor) {
                bool overlaps = false;
                if (!previousMouths.Query(Bounds(triangle), m_epsilon, [&](std::uint32_t candidate) {
                        return MouthTriangleOverlapStep(triangle, m_allMouthTriangles[candidate], overlaps);
                    }, m_work)) {
                    return Fail(overlaps ? "river mouth corridors overlap ambiguously"
                                         : "river mouth intersection exceeded its operation budget");
                }
                m_allMouthTriangles.push_back(triangle);
                if (m_allMouthTriangles.size() > MAX_ZONE_TRIANGLES) {
                    return Fail("river mouth geometry exceeds its bounded triangle budget");
                }
            }
        }
        if (!m_mouthIndex.Build(m_allMouthTriangles)) {
            return Fail("river mouth split index exceeds its budget");
        }
        return true;
    }

    /// @brief 多角形を和集合の三角形と被覆の三角形へ足す。上限を超えたら false。
    bool AppendPolygons(const std::vector<Polygon2>& polygons)
    {
        for (const Polygon2& polygon : polygons) {
            if (!AddPolygonTriangles(polygon, m_pointPool, m_epsilon, m_unionTriangles, m_followsRiver)
                || !AddPolygonToCoverage(polygon, m_coveredTriangles)) {
                return false;
            }
        }
        return m_unionTriangles.size() <= MAX_ZONE_TRIANGLES && m_coveredTriangles.size() <= MAX_ZONE_TRIANGLES;
    }

    /// @brief 1 つのソースの三角形を、河口の帯の境界で分割し、既に覆われた領域を除いて accepted へ集める。
    bool CollectAcceptedFragments(std::size_t sourceIndex, const TriangleIndex& coveredIndex,
        std::vector<Polygon2>& accepted)
    {
        // 弧長方向の遷移はサンプリング済みの河川断面に含まれる。
        const bool needsMouthBoundarySplit = !m_followsRiver
            && (m_isMouthReceiver[sourceIndex] || m_sourceMouthCount[sourceIndex] > 0);
        for (const Triangle2& triangle : m_sourceTriangles[sourceIndex]) {
            std::vector<Polygon2> fragments{{{triangle.points[0], triangle.points[1], triangle.points[2]}}};
            if (needsMouthBoundarySplit && !m_allMouthTriangles.empty()
                && !ClipByIndex(ClipMode::SPLIT, fragments, m_mouthIndex.Triangles(), m_mouthIndex, m_epsilon, m_work)) {
                return Fail("river mouth boundary split exceeded its bounded work budget");
            }
            if (!ClipByIndex(ClipMode::SUBTRACT, fragments, coveredIndex.Triangles(), coveredIndex, m_epsilon, m_work)) {
                return Fail("source union exceeded its bounded work budget");
            }
            accepted.insert(accepted.end(), std::make_move_iterator(fragments.begin()),
                std::make_move_iterator(fragments.end()));
            if (accepted.size() > MAX_ZONE_TRIANGLES) {
                return Fail("source union exceeds its triangle budget");
            }
        }
        return true;
    }

    /// @brief 精度の衝突の有無に応じた、和集合の出力が失敗した理由を記録する。
    bool FailUnionOutput(const char* fallbackReason)
    {
        if (m_pointPool.HasPrecisionCollision()) {
            return Fail("union geometry is below numeric tolerance or collapses at float precision");
        }
        return Fail(fallbackReason);
    }

    /// @brief ソースを優先順に並べ、既に覆われた領域を除いて和集合へ足し、T 字の接合を分割する。
    bool BuildUnion()
    {
        std::vector<std::size_t> sourceOrder(m_sources.size());
        std::iota(sourceOrder.begin(), sourceOrder.end(), 0u);
        std::stable_sort(sourceOrder.begin(), sourceOrder.end(), [&](std::size_t a, std::size_t b) {
            return PreferredSource(a, b, m_sources);
        });
        // 元のメッシュが粗くても河口の補間を保つため、採用したメッシュを帯状領域の境界で分割する。
        for (const std::size_t sourceIndex : sourceOrder) {
            TriangleIndex coveredIndex;
            if (!coveredIndex.Build(m_coveredTriangles)) {
                return Fail("union coverage index exceeds its budget");
            }
            std::vector<Polygon2> accepted;
            if (!CollectAcceptedFragments(sourceIndex, coveredIndex, accepted)) {
                return false;
            }
            if (!AppendPolygons(accepted)) {
                return FailUnionOutput("source union exceeds the bounded Zone output budget");
            }
        }
        // 和集合の頂点数を確かめ、T 字の接合を分割して隙間を無くす。
        if (m_unionTriangles.empty() || m_pointPool.Points().size() > MAX_ZONE_VERTICES) {
            return Fail("Zone union has no finite output triangles");
        }
        if (!SplitTJunctions(m_pointPool, m_unionTriangles, m_epsilon, m_work, m_followsRiver)) {
            return FailUnionOutput("Zone T-junction split exceeded the bounded output budget");
        }
        return true;
    }

    /// @brief 使われる頂点だけを詰め直して頂点と三角形を登録する。位置は厳密な座標から求める。
    bool EmitGeometry()
    {
        auto& geometry = m_built.geometry;
        geometry.shape = WaterSurfaceShape::SPLINE_LAKE;
        geometry.worldBaseY = m_owner.worldPosition.y;
        geometry.footprintTriangles.reserve(m_unionTriangles.size());
        geometry.triangles.reserve(m_unionTriangles.size());
        geometry.vertices.reserve(m_pointPool.Points().size());
        constexpr auto unusedVertex = std::numeric_limits<std::uint32_t>::max();
        std::vector<std::uint32_t> vertexMap(m_pointPool.Points().size(), unusedVertex);
        for (const auto& triangle : m_unionTriangles) {
            for (const auto index : triangle) {
                vertexMap[index] = 0;
            }
        }
        m_exactPoints.reserve(m_pointPool.Points().size());
        for (std::size_t i = 0; i < m_pointPool.Points().size(); ++i) {
            if (m_followsRiver && vertexMap[i] == unusedVertex) {
                continue;
            }
            vertexMap[i] = static_cast<std::uint32_t>(geometry.vertices.size());
            m_exactPoints.push_back(m_pointPool.ExactPoints()[i]);
            const Point2& point = m_pointPool.Points()[i];
            WaterSplineVertex vertex;
            vertex.worldPosition = {static_cast<float>(point.x), geometry.worldBaseY, static_cast<float>(point.z)};
            vertex.localPosition = ToOwnerLocal(point, 0.0f, m_owner);
            if (!math::IsFinite(vertex.localPosition) || !math::IsFinite(vertex.worldPosition)) {
                return Fail("a Zone vertex cannot be represented in owner space");
            }
            geometry.vertices.push_back(vertex);
        }
        for (const auto& indices : m_unionTriangles) {
            WaterSplineTriangle triangle;
            triangle.indices = {vertexMap[indices[0]], vertexMap[indices[1]], vertexMap[indices[2]]};
            geometry.triangles.push_back(triangle);
            geometry.footprintTriangles.push_back(triangle);
        }
        m_built.sourceCount = static_cast<std::uint32_t>(m_sources.size());
        m_built.mouthCount = static_cast<std::uint32_t>(m_mouths.size());
        return true;
    }

    /// @brief メッシュを分割して最終処理し、要求されたセルの大きさを満たすかを確かめる。
    bool RefineGeometry()
    {
        const float cellSize = m_options.maximumWorldCellSize;
        if (!FinalizeWaterSplineSnapshot(m_built.geometry, cellSize)) {
            return Fail("Zone mesh refinement or BVH finalization failed");
        }
        if (!m_built.geometry.meshQualityLimited && m_built.geometry.maximumWorldEdgeLength > cellSize
            * (1.0f + 16.0f * std::numeric_limits<float>::epsilon())) {
            return Fail("Zone mesh refinement could not meet the requested cell size within budget");
        }
        return true;
    }

    /// @brief 属性を解決できなかった理由を失敗として記録する。
    bool FailAttributes()
    {
        if (m_attributePrecisionAmbiguous) {
            return Fail("a union vertex is outside a winning source within float rounding uncertainty");
        }
        if (m_attributeWorkExceeded) {
            return Fail("Zone attribute validation exceeded its bounded work budget");
        }
        return Fail("a union vertex has no finite source attributes");
    }

    /// @brief 全頂点の高さ・水深・流速・材質の混合を解決して書き込む。
    bool ApplyVertexAttributes()
    {
        if (m_options.blendMaterials) {
            m_built.materials.reserve(m_built.geometry.vertices.size());
        }
        for (WaterSplineVertex& vertex : m_built.geometry.vertices) {
            const Point2 point{vertex.worldPosition.x, vertex.worldPosition.z};
            WaterSplineSample resolved;
            WaterZoneMaterialSample material;
            if (!ResolveAttributes(point, resolved, material)) {
                return FailAttributes();
            }
            vertex.worldPosition.y = resolved.baseHeight;
            vertex.localPosition = ToOwnerLocal(point, resolved.baseHeightOffset, m_owner);
            vertex.worldVelocity = resolved.worldVelocity;
            vertex.baseHeightOffset = resolved.baseHeightOffset;
            vertex.depth = resolved.depth;
            vertex.horizonMaterialWeight = resolved.horizonMaterialWeight;
            if (m_options.blendMaterials) {
                m_built.materials.push_back(material);
            }
            if (!math::IsFinite(vertex.localPosition) || !math::IsFinite(vertex.worldPosition) || !math::IsFinite(vertex.worldVelocity)
                || !std::isfinite(vertex.baseHeightOffset)) {
                return Fail("a Zone vertex cannot be represented in owner space");
            }
        }
        return true;
    }

    /// @brief 派生データを作り直し、範囲と境界辺を検査して結果を確定する。
    bool CompleteSnapshot()
    {
        if (!RebuildWaterSplineSnapshotDerivedData(m_built.geometry)) {
            return Fail("Zone attributes or BVH could not be rebuilt after shared refinement");
        }
        if (!HasValidWaterSplineExtents(m_built.geometry, m_owner)) {
            return Fail("Zone local or transformed extents are not safely representable");
        }
        if (!BuildBoundaryEdges(m_built.geometry.triangles, m_built.geometry.vertices,
                m_exactPoints, m_epsilon, m_built.boundaryEdges)) {
            return Fail("Zone boundary topology is non-manifold or empty");
        }
        m_built.geometry.horizonMouth = m_sources[0].geometry->horizonMouth;
        return true;
    }

    /// @brief 選んだソースの高さを、所有元から見た相対値にする。
    double OwnerRelativeOffset(std::size_t sourceIndex, const WaterSplineSample& sample) const
    {
        return static_cast<double>(m_sources[sourceIndex].geometry->worldBaseY)
            - static_cast<double>(m_owner.worldPosition.y) + sample.baseHeightOffset;
    }

    /// @brief 点の周りの単精度丸め誤差の範囲を求めて s へ記録する。
    void PrepareQuery(const Point2& point, PointSamples& s) const
    {
        s.query = Point2{static_cast<float>(point.x), static_cast<float>(point.z)};
        s.roundingRadius = FloatRoundingRadius(s.query) * (m_followsRiver ? 4.0 : 1.0);
        s.queryBounds = Bounds2{s.query.x - s.roundingRadius, s.query.z - s.roundingRadius,
            s.query.x + s.roundingRadius, s.query.z + s.roundingRadius};
    }

    /// @brief 1 つのソースで点をサンプルする。覆われない点は、河川に沿う場合に丸め誤差内の三角形で補う。
    /// @return 演算予算を超えたときだけ false。
    bool SampleSource(std::size_t sourceIndex, const Point2& point, PointSamples& s)
    {
        const auto& geometry = *m_sources[sourceIndex].geometry;
        s.hasSample[sourceIndex] = TrySampleWaterSpline(geometry, static_cast<float>(point.x),
            static_cast<float>(point.z), s.samples[sourceIndex]);
        if (s.hasSample[sourceIndex] || !m_followsRiver || s.roundingRadius <= 0.0) {
            return true;
        }
        if (m_sourceIndices[sourceIndex].Query(s.queryBounds, s.roundingRadius, [&](std::uint32_t candidate) {
                if (!s.hasSample[sourceIndex] && TriangleCoversWithinRounding(s.query,
                        m_sourceIndices[sourceIndex].Triangles()[candidate], s.roundingRadius)) {
                    s.samples[sourceIndex] = SampleRoundedFootprint(geometry, FootprintTriangles(geometry)[candidate],
                        s.query);
                    s.hasSample[sourceIndex] = true;
                }
                return true;
            }, m_work)) {
            return true;
        }
        m_attributeWorkExceeded = true;
        return false;
    }

    /// @brief ソースごとに点を引き、点を覆うものの中から優先するソースを決める。候補が無ければ false。
    bool GatherSamples(const Point2& point, PointSamples& s)
    {
        bool anySample = false;
        PrepareQuery(point, s);
        for (std::size_t sourceIndex = 0; sourceIndex < m_sources.size(); ++sourceIndex) {
            if (!SampleSource(sourceIndex, point, s)) {
                return false;
            }
            if (!s.hasSample[sourceIndex]) {
                continue;
            }
            if (!anySample || PreferredSource(sourceIndex, s.normalWinner, m_sources)) {
                s.normalWinner = sourceIndex;
            }
            anySample = true;
        }
        return anySample;
    }

    /// @brief 覆わないソースが、河口の帯に含まれるなどして点を覆うべきかを判定する。
    bool IsUncoveredSourceRequired(std::size_t sourceIndex, const Point2& point, const PointSamples& s) const
    {
        if (PreferredSource(sourceIndex, s.normalWinner, m_sources)) {
            return true;
        }
        if (!m_isMouthReceiver[s.normalWinner]) {
            return false;
        }
        for (const MouthGeometry& mouth : m_mouthGeometry) {
            if (mouth.input.sourceIndex != sourceIndex || mouth.input.receiverIndex != s.normalWinner) {
                continue;
            }
            const double dx = point.x - mouth.input.endpoint.x;
            const double dz = point.z - mouth.input.endpoint.z;
            const double distance = dx * mouth.input.inwardDirection.x
                + dz * mouth.input.inwardDirection.y;
            if (distance >= -m_epsilon && distance <= mouth.input.blendLength + m_epsilon) {
                return true;
            }
        }
        return false;
    }

    /// @brief 点を覆うべきソースの境界が、丸め誤差の範囲で曖昧でないことを確かめる。
    bool CheckSourceBoundary(std::size_t sourceIndex, const PointSamples& s)
    {
        bool sourceBoundaryUncertain = false;
        if (m_sourceIndices[sourceIndex].Query(s.queryBounds, s.roundingRadius,
                [&](std::uint32_t candidate) {
                    sourceBoundaryUncertain = TriangleCoversWithinRounding(s.query,
                        m_sourceIndices[sourceIndex].Triangles()[candidate], s.roundingRadius);
                    return !sourceBoundaryUncertain;
                }, m_work)) {
            return true;
        }
        if (sourceBoundaryUncertain) {
            m_attributePrecisionAmbiguous = true;
            return false;
        }
        m_attributeWorkExceeded = true;
        return false;
    }

    /// @brief 点を覆わないソースのうち、覆うべきものの境界を調べる。曖昧・予算超過なら false。
    bool CheckUncoveredSources(const Point2& point, const PointSamples& s)
    {
        for (std::size_t sourceIndex = 0; !m_followsRiver && sourceIndex < m_sources.size(); ++sourceIndex) {
            if (s.hasSample[sourceIndex]) {
                continue;
            }
            if (!IsUncoveredSourceRequired(sourceIndex, point, s) || s.roundingRadius <= 0.0) {
                continue;
            }
            if (!CheckSourceBoundary(sourceIndex, s)) {
                return false;
            }
        }
        return true;
    }

    /// @brief 河口の帯に点が入るなら、その河口と smoothstep の重みを選ぶ。
    SelectedMouth SelectMouth(const Point2& point, const PointSamples& s) const
    {
        SelectedMouth selected;
        for (const MouthGeometry& mouth : m_mouthGeometry) {
            const std::size_t riverIndex = mouth.input.sourceIndex;
            if (!s.hasSample[riverIndex]
                || (s.normalWinner != mouth.input.receiverIndex && s.normalWinner != riverIndex)) {
                continue;
            }
            const double dx = point.x - mouth.input.endpoint.x;
            const double dz = point.z - mouth.input.endpoint.z;
            const double distance = mouth.input.riverEndpointDistance >= 0.0f
                ? std::abs(s.samples[riverIndex].riverDistance - mouth.input.riverEndpointDistance)
                : dx * mouth.input.inwardDirection.x + dz * mouth.input.inwardDirection.y;
            if (distance < -m_epsilon || distance > mouth.input.blendLength + m_epsilon) {
                continue;
            }
            selected.mouth = &mouth;
            selected.river = riverIndex;
            const double t = (std::clamp)(distance / mouth.input.blendLength, 0.0, 1.0);
            selected.weight = t * t * (3.0 - 2.0 * t);
            break;
        }
        return selected;
    }

    /// @brief 河口が選ばれたとき、川と湖の高さ・水深・流速を河口の重みでブレンドする。
    void BlendMouth(const SelectedMouth& selected, const PointSamples& s, WaterSplineSample& resolved,
        WaterZoneMaterialSample& material, double& baseHeightOffset) const
    {
        const std::size_t receiverIndex = selected.mouth->input.receiverIndex;
        const double mouthWeight = selected.weight;
        material = {static_cast<std::uint32_t>(receiverIndex), static_cast<std::uint32_t>(selected.river),
            static_cast<float>(mouthWeight)};
        const bool localReceiver = receiverIndex != 0 || (m_followsRiver
            && IsRiverSurface(m_sources[receiverIndex].geometry->shape));
        const WaterSplineSample& receiver = localReceiver && s.hasSample[receiverIndex]
            ? s.samples[receiverIndex] : selected.mouth->receiverEndpoint;
        const WaterSplineSample& river = s.samples[selected.river];
        const double receiverOffset = OwnerRelativeOffset(receiverIndex, receiver);
        const double riverOffset = OwnerRelativeOffset(selected.river, river);
        baseHeightOffset = receiverOffset + (riverOffset - receiverOffset) * mouthWeight;
        resolved.depth = static_cast<float>(receiver.depth
            + (static_cast<double>(river.depth) - receiver.depth) * mouthWeight);
        resolved.worldVelocity = receiver.worldVelocity * static_cast<float>(1.0 - mouthWeight)
            + river.worldVelocity * static_cast<float>(mouthWeight);
        resolved.baseHeightGradient = receiver.baseHeightGradient * static_cast<float>(1.0 - mouthWeight)
            + river.baseHeightGradient * static_cast<float>(mouthWeight);
    }

    /// @brief 結果を float に丸め、有限であることと範囲内であることを確かめて確定する。
    bool FinalizeSample(const PointSamples& s, double baseHeightOffset, WaterSplineSample& resolved) const
    {
        const double worldBaseHeight = static_cast<double>(m_owner.worldPosition.y) + baseHeightOffset;
        if (!std::isfinite(baseHeightOffset) || std::abs(baseHeightOffset) > std::numeric_limits<float>::max()
            || !std::isfinite(worldBaseHeight) || std::abs(worldBaseHeight) > std::numeric_limits<float>::max()) {
            return false;
        }
        resolved.baseHeightOffset = static_cast<float>(baseHeightOffset);
        resolved.baseHeight = static_cast<float>(worldBaseHeight);
        resolved.horizonMaterialWeight = s.hasSample[0] ? s.samples[0].horizonMaterialWeight : 0.0f;
        resolved.depth = (std::clamp)(resolved.depth, 0.0f, m_options.maximumWaterDepth);
        return std::isfinite(resolved.depth) && math::IsFinite(resolved.worldVelocity)
            && math::IsFinite(resolved.baseHeightGradient);
    }

    /// @brief 点の水面属性 (高さ・水深・流速) と材質の混合を、ソースと河口から解決する。
    bool ResolveAttributes(const Point2& point, WaterSplineSample& resolved, WaterZoneMaterialSample& material)
    {
        PointSamples s;
        if (!GatherSamples(point, s) || !CheckUncoveredSources(point, s)) {
            return false;
        }
        resolved = s.samples[s.normalWinner];
        material.receiver = material.source = static_cast<std::uint32_t>(s.normalWinner);
        double baseHeightOffset = OwnerRelativeOffset(s.normalWinner, resolved);
        const SelectedMouth selected = SelectMouth(point, s);
        if (selected.mouth) {
            BlendMouth(selected, s, resolved, material, baseHeightOffset);
        }
        return FinalizeSample(s, baseHeightOffset, resolved);
    }

    std::span<const WaterZoneSource> m_sources; ///< 統合する水面。
    std::span<const WaterZoneMouthInput> m_mouths; ///< 河口の入力。
    const Transform& m_owner; ///< 所有元の姿勢。
    WaterZoneBuildOptions m_options; ///< 水深の上限・セルの大きさ・材質の混合。
    std::string& m_diagnostic; ///< 失敗理由の出力先。
    std::size_t m_work = 0; ///< 消費した演算量。MAX_ZONE_WORK で打ち切る。
    double m_epsilon = 0.0; ///< 座標の大きさに応じた許容誤差。
    bool m_followsRiver = false; ///< 全河口が川の距離で接続されているか。
    std::vector<std::vector<Triangle2>> m_sourceTriangles; ///< ソースごとの XZ 平面の三角形。
    std::vector<TriangleIndex> m_sourceIndices; ///< ソースごとの三角形索引。
    std::vector<MouthGeometry> m_mouthGeometry; ///< 河口ごとの帯状領域。
    std::vector<std::uint32_t> m_sourceMouthCount; ///< ソースごとの河口数。
    std::array<bool, MAX_ZONE_SOURCES> m_isMouthReceiver{}; ///< 河口の受け側になるソース。
    std::vector<Triangle2> m_allMouthTriangles; ///< 全河口の三角形。
    TriangleIndex m_mouthIndex; ///< 全河口の三角形の索引。
    PointPool m_pointPool; ///< 和集合の頂点を共有する点プール。
    std::vector<std::array<std::uint32_t, 3>> m_unionTriangles; ///< 和集合の三角形 (点プールの添字)。
    std::vector<Triangle2> m_coveredTriangles; ///< 既に覆われた領域の三角形。
    std::vector<Point2> m_exactPoints; ///< 出力頂点の厳密な座標。
    WaterZoneSnapshot m_built; ///< 構築中の結果。
    bool m_attributePrecisionAmbiguous = false; ///< 属性の解決が丸め誤差で曖昧になったか。
    bool m_attributeWorkExceeded = false; ///< 属性の解決で演算予算を超えたか。
};
}

bool BuildWaterZoneSnapshot(std::span<const WaterZoneSource> sources,
    std::span<const WaterZoneMouthInput> mouths, const Transform& ownerTransform,
    const WaterZoneBuildOptions& options, WaterZoneSnapshot& out, std::string& diagnostic)
{
    ZoneBuilder builder(sources, mouths, ownerTransform, options, diagnostic);
    return builder.Build(out);
}
}
