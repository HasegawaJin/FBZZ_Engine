/// @file    OcclusionCullerRaster.cpp
/// @brief   遮蔽物の三角形・四角形・多角形・箱を、投影して深度画像へ書き込む (ラスタライズ)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "OcclusionCullerInternal.hpp"
#include <Math/Simd/Simd.hpp>
#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>


namespace fbzz::renderer {

using occlusion_detail::DepthTarget;
using occlusion_detail::HasVisibleAabbCorner;
using occlusion_detail::HasVisibleDepthCell;
using occlusion_detail::ProjectBoxPlane;
using occlusion_detail::ProjectPoint;
using occlusion_detail::ProjectedBounds;
using occlusion_detail::ProjectedPoint;
using occlusion_detail::ProjectionCamera;
using occlusion_detail::ReadCornerDepth;
using occlusion_detail::TestProjectedBounds;

namespace {

/// 三角形の頂点数。
constexpr size_t TRIANGLE_CORNERS = 3;

/// @brief 連続する三角形の逆向きの共有辺を探し、始点と第 3 頂点を共有対角線に揃える。
bool FindAdjacentQuad(std::span<const uint32_t, TRIANGLE_CORNERS> face,
    std::span<const uint32_t, TRIANGLE_CORNERS> next, std::array<uint32_t, 4>& quad)
{
    // face の 3 辺を順に見て、next がその逆向きの辺を持つ (= 辺を共有して連続している) かを探す。
    for (size_t edge = 0; edge < face.size(); ++edge) {
        const uint32_t diagonalEnd = face[edge];
        const uint32_t diagonalStart = face[(edge + 1) % face.size()];
        const auto shared = std::find(next.begin(), next.end(), diagonalStart);
        if (shared == next.end()) {
            continue;
        }
        const size_t nextCorner = static_cast<size_t>(shared - next.begin());
        if (next[(nextCorner + 1) % next.size()] != diagonalEnd) {
            continue;
        }
        quad = {diagonalStart, face[(edge + 2) % face.size()], diagonalEnd, next[(nextCorner + 2) % next.size()]};
        return true;
    }
    return false;
}

} // namespace

void OcclusionCuller::RasterIndexedTriangles(std::span<const math::Vector3> vertices,
    std::span<const uint32_t> indices, bool doubleSided)
{
    // インデックス付きの三角形リスト (静的メッシュ) を遮蔽物として登録する。
    // 隣り合う 2 枚が四角形を作れるなら 1 つの四角形としてまとめて登録し、そうでなければ三角形ごとに登録する。
    // 四角形の方が、2 枚の三角形では取りこぼす対角線上のセルまで覆えるため。

    // 入力が不正 (3 の倍数でない・頂点数を超えるインデックスがある) なら何も登録しない。
    if (indices.size() % TRIANGLE_CORNERS != 0 || std::any_of(indices.begin(), indices.end(), [&](uint32_t index) {
        return index >= vertices.size();
    })) {
        return;
    }

    // 三角形を 1 枚ずつ見る。次の三角形とまとめられたら 2 枚ぶん進む。
    for (size_t offset = 0; offset < indices.size(); offset += TRIANGLE_CORNERS) {
        const auto triangle = indices.subspan(offset).first<TRIANGLE_CORNERS>();
        std::array<uint32_t, 4> quad{};
        const bool adjacent = indices.size() - offset >= 2 * TRIANGLE_CORNERS
            && FindAdjacentQuad(triangle, indices.subspan(offset + TRIANGLE_CORNERS).first<TRIANGLE_CORNERS>(), quad);
        // 凸な連続面はまとめて対角線上の被覆を保ち、結合できない場合は元の三角形を使う。
        if (adjacent && RasterPolygon(
            std::array{vertices[quad[0]], vertices[quad[1]], vertices[quad[2]], vertices[quad[3]]}, doubleSided)) {
            offset += TRIANGLE_CORNERS;
            continue;
        }
        const std::array face{vertices[triangle[0]], vertices[triangle[1]], vertices[triangle[2]]};
        RasterPolygon(face, doubleSided);
    }
}

namespace {


/// 辺 p→q に対する点 (x, y) の向き (外積)。符号が点が辺の左右どちらにあるかを表す。
double EdgeSide(const ProjectedPoint& p, const ProjectedPoint& q, double x, double y)
{
    return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x);
}

/// 被覆判定の辺の係数。
struct CoverageEdge {
    double x, y, constant, inset, deltaY, cornerX, cornerY;  ///< 被覆判定の辺の係数。
};

/// D3D の時計回り表面だけを採用し、地形の裏側から遮蔽を作らない。
/// 各頂点が前の辺の正しい側 (時計回り) にあるかを確かめ、裏向き・潰れた多角形は false。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Underestimated rasterization.
template <size_t COUNT>
bool IsClockwisePolygon(const std::array<ProjectedPoint, COUNT>& points)
{
    for (size_t i = 0; i < COUNT; ++i) {
        const auto& next = points[(i + 2) % COUNT];
        if (EdgeSide(points[i], points[(i + 1) % COUNT], next.x, next.y) <= 1.0e-8) {
            return false;
        }
    }
    return true;
}

/// 各辺について、「セルの 4 隅のうち辺から最も内側に出る隅」で内外判定するための係数を事前計算する。
/// セルの全体が辺の内側にあるときだけ、そのセルを覆われているとみなせる。
template <size_t COUNT>
std::array<CoverageEdge, COUNT> BuildCoverageEdges(const std::array<ProjectedPoint, COUNT>& points)
{
    // セルの被覆を判定するときの余裕 (画素単位)。辺ぎりぎりのセルを塗って過大評価しないよう、少し内側に寄せる。
    constexpr double margin = 0.002;
    std::array<CoverageEdge, COUNT> edges{};
    for (size_t e = 0; e < COUNT; ++e) {
        const auto& p = points[e];
        const auto& q = points[(e + 1) % COUNT];
        const double nx = p.y - q.y, ny = q.x - p.x;
        const double inset = margin * (std::abs(nx) + std::abs(ny));
        edges[e] = {nx,ny,-nx * p.x - ny * p.y + std::min(nx,0.0) + std::min(ny,0.0) - inset,inset,
            q.y - p.y, q.y > p.y ? 1.0 : 0.0, q.x > p.x ? 0.0 : 1.0};
    }
    return edges;
}

/// セル (x, y) が、すべての辺の内側に完全に入っているか。
template <size_t COUNT>
bool IsCellCovered(const std::array<ProjectedPoint, COUNT>& points, const std::array<CoverageEdge, COUNT>& edges, int x, int y)
{
    for (size_t e = 0; e < COUNT; ++e) {
        const auto& p = points[e];
        const auto& line = edges[e];
        const double sx = x + line.cornerX, sy = y + line.cornerY;
        if (line.y * (sy - p.y) - line.deltaY * (sx - p.x) <= line.inset) {
            return false;
        }
    }
    return true;
}

/// 被覆を調べる 1 行 (行番号と、x の探索範囲の両端)。
struct CoverageRow {
    int y;                ///< 行番号。
    double firstBoundary; ///< 探索する x の下限。
    double lastBoundary;  ///< 探索する x の上限。
};

/// 1 行ぶんの被覆セルへ深度を書く。辺の式から被覆される x の範囲 [lower, upper] を直接求める (全セルを調べる必要がなくなり速い)。
/// Clamp と floor/ceil は単調なので、半平面の境界を集約してから一度だけセル番号に丸める。書いたセルがあれば true。
template <size_t COUNT>
bool FillCoveredRow(const std::array<ProjectedPoint, COUNT>& points, const std::array<CoverageEdge, COUNT>& edges,
    const CoverageRow& row, float depth, float* depths)
{
    constexpr int kWidth = OcclusionCuller::kWidth;
    const int y = row.y;
    double lower = row.firstBoundary, upper = row.lastBoundary;
    for (size_t e = 0; e < COUNT && lower < upper; ++e) {
        const auto& line = edges[e];
        const double value = line.y * y + line.constant;
        if (line.x > 0) {
            lower = std::max(lower, -value / line.x + 1.0e-6);
        } else if (line.x < 0) {
            upper = std::min(upper, -value / line.x - 1.0e-6);
        } else if (value <= 0) {
            lower = upper;
        }
    }
    if (lower >= upper) {
        return false;
    }
    // 求めた範囲をセル番号へ丸め、端のセルは念のため厳密に確かめて、覆われていなければ内側へ寄せる。
    int x0 = int(std::floor(std::clamp(lower, -1.0, double(kWidth)))) + 1;
    int x1 = int(std::ceil(std::clamp(upper, -1.0, double(kWidth)))) - 1;
    while (x0 <= x1 && !IsCellCovered(points, edges, x0, y)) {
        ++x0;
    }
    while (x0 < x1 && !IsCellCovered(points, edges, x1, y)) {
        --x1;
    }
    // 範囲内のセルに深度を書く。すでに手前の値が入っていればそれを残す (min)。
    for (int x = x0; x <= x1; ++x) {
        depths[y * kWidth + x] = std::min(depths[y * kWidth + x], depth);
    }
    return x0 <= x1;
}

template <size_t COUNT>
bool RasterProjectedPolygon(const std::array<ProjectedPoint, COUNT>& points, const DepthTarget& target)
{
    // 投影済みの凸多角形 (三角形か四角形) を、深度画像へ登録する中心の関数。
    // 画素のセルを「完全に覆う」ものだけに、多角形の最も遠い深度 (わずかに遠くへ丸めたもの) を書く (過小評価の保守的ラスタライズ)。
    // こうすると、実際には隠れていない部分を「隠れている」と誤判定することがない。
    // 戻り値は、多角形を処理できたか (false は裏向きなどで登録できなかった意味。呼び出し側が別の分け方を試す)。
    constexpr int kWidth = OcclusionCuller::kWidth, kHeight = OcclusionCuller::kHeight;
    // 多角形を囲む矩形と、最も遠い深度を求める。
    double left = points[0].x, right = left, top = points[0].y, bottom = top, farthest = points[0].z;
    for (size_t i = 1; i < COUNT; ++i) {
        left = std::min(left, points[i].x);
        right = std::max(right, points[i].x);
        top = std::min(top, points[i].y);
        bottom = std::max(bottom, points[i].y);
        farthest = std::max(farthest, points[i].z);
    }
    // 矩形を画面内に切り詰める。完全なセルが 1 つも入らない小ささなら、何も塗れないので終わり。
    left = std::max(left, 0.0);
    right = std::min(right, double(kWidth));
    top = std::max(top, 0.0);
    bottom = std::min(bottom, double(kHeight));
    if (right - left < 1 || bottom - top < 1) {
        return true;
    }
    // 完全に含まれるセルの範囲 (左端・上端は切り上げ、右端・下端は切り捨て)。
    const int firstX = int(std::ceil(left)), lastX = int(std::floor(right)) - 1;
    const int firstY = int(std::ceil(top)), endY = int(std::floor(bottom));
    // 外接矩形に完全なセルが無ければ、その一部である三角形がセルを覆うこともない。
    if (firstX > lastX || firstY >= endY) {
        return true;
    }
    if (!IsClockwisePolygon(points)) {
        return false;
    }
    // 書き込む深度。最も遠い頂点の深度を 0〜1 に直し、次に大きい float へ丸めて、実際より遠い側に倒す (過小評価)。
    const float depth = std::nextafter(float(std::clamp(
        (farthest - target.nearZ) / (target.farZ - target.nearZ), 0.0, 1.0)),
        std::numeric_limits<float>::infinity());
    const auto edges = BuildCoverageEdges(points);
    const double firstBoundary = firstX - 1.0, lastBoundary = lastX + 1.0;
    for (int y = firstY; y < endY; ++y) {
        target.hasDepth = FillCoveredRow(points, edges, {y, firstBoundary, lastBoundary}, depth, target.depths) || target.hasDepth;
    }
    return true;
}

} // namespace

bool OcclusionCuller::RasterPolygon(std::span<const math::Vector3> vertices, bool doubleSided)
{
    // ワールド空間の三角形か四角形を投影して、RasterProjectedPolygon で深度画像へ登録する。
    // 投影できない頂点があれば false を返す。doubleSided が true なら裏向きでも登録できるよう頂点順を直す。

    // 無効なビューでは何も登録しない。
    if (!m_valid) {
        return false;
    }
    // 全頂点を画素座標へ投影する。
    std::array<ProjectedPoint,4> points{};
    for (size_t i = 0; i < vertices.size(); ++i) {
        if (!ProjectPoint(vertices[i], m_view, m_proj, m_nearZ, points[i])) {
            return false;
        }
    }
    // 両面描画なら、画面上で反時計回りの面は頂点順を入れ替えて時計回りに揃える (裏面を登録しないための向き判定を通すため)。
    if (doubleSided) {
        // 始点を固定して反転し、四角形の共有対角線を維持する。
        const double winding = (points[1].x - points[0].x) * (points[2].y - points[0].y)
            - (points[1].y - points[0].y) * (points[2].x - points[0].x);
        if (winding < 0) {
            std::reverse(points.begin() + 1, points.begin() + vertices.size());
        }
    }
    // 頂点数 (3 か 4) に応じたテンプレートを呼ぶ。
    const DepthTarget target{m_nearZ, m_farZ, m_depth, m_hasDepth};
    if (vertices.size() == 3) {
        return RasterProjectedPolygon(std::array{points[0],points[1],points[2]}, target);
    }
    return RasterProjectedPolygon(points, target);
}

namespace {
/// 箱の 8 頂点を、必要になったときだけ投影して使い回す仕組み。tested = 投影を試した頂点、valid = 投影に成功した頂点のビット。
struct LazyBoxCorners {
    const math::Vector3& low;                  ///< 箱の最小点 (ワールド)。
    const math::Vector3& high;                 ///< 箱の最大点 (ワールド)。
    const math::Matrix4& view;                 ///< ビュー行列。
    const math::Matrix4& projection;           ///< 射影行列。
    float nearZ;                               ///< ニアクリップ距離。
    std::array<ProjectedPoint, 8> points{};    ///< 投影した頂点。
    unsigned tested = 0;                       ///< 投影を試した頂点のビット。
    unsigned valid = 0;                        ///< 投影に成功した頂点のビット。

    /// 頂点 index を (まだなら) 投影し、使える点なら true を返す。
    /// 頂点番号から「x/y/z のどれが high 側か」を表すビットへの対応表 AXES を使う。
    bool Project(size_t index)
    {
        constexpr std::array<size_t,8> AXES{0,1,3,2,4,5,7,6};
        const unsigned bit = 1u << index;
        if (!(tested & bit)) {
            tested |= bit;
            const size_t axes = AXES[index];
            if (ProjectPoint({(axes & 1) ? high.x : low.x, (axes & 2) ? high.y : low.y, (axes & 4) ? high.z : low.z},
                view, projection, nearZ, points[index])) {
                valid |= bit;
            }
        }
        return (valid & bit) != 0;
    }
};

/// 箱が既存の遮蔽物にすっかり隠れているかを返す。隠れていれば、登録しても何も変わらないので省ける。
/// まず上端の 1 頂点で近道の検査をし、その後で 8 頂点の外接矩形で箱全体が隠れているかを調べる。
bool IsBoxHiddenByDepth(LazyBoxCorners& corners, const DepthTarget& target)
{
    constexpr size_t TOP_CORNER = 3;
    constexpr unsigned ALL_CORNERS = 0xFF;
    const auto& low = corners.low;
    const auto& high = corners.high;
    auto& points = corners.points;
    if (!(target.hasDepth && low.x <= high.x && low.y <= high.y && low.z <= high.z
        && corners.Project(TOP_CORNER) && !HasVisibleAabbCorner(points[TOP_CORNER], target.nearZ, target.farZ, target.depths))) {
        return false;
    }
    const ProjectionCamera camera{corners.view, corners.projection, corners.nearZ};
    const unsigned lowMask = ProjectBoxPlane(low, high, low.z, camera, points.data());
    const unsigned highMask = ProjectBoxPlane(low, high, high.z, camera, points.data() + 4);
    corners.valid = lowMask | (highMask << 4);
    corners.tested = ALL_CORNERS;
    if (corners.valid != ALL_CORNERS) {
        return false;
    }
    const double infinity = std::numeric_limits<double>::infinity();
    ProjectedBounds bounds{infinity,infinity,-infinity,-infinity,target.farZ};
    // 面と外接矩形で同じ頂点投影を共有する。外接矩形と最前面の深度を求める。
    for (const auto& point : points) {
        bounds.minX = std::min(bounds.minX, point.x);
        bounds.maxX = std::max(bounds.maxX, point.x);
        bounds.minY = std::min(bounds.minY, point.y);
        bounds.maxY = std::max(bounds.maxY, point.y);
        bounds.nearest = std::min(bounds.nearest, point.z);
    }
    // 面は投影済み 8 頂点の部分集合。箱に完全なセルがなければ、どの面も深度を書かない。
    if (std::ceil(std::max(bounds.minX, 0.0)) >= std::floor(std::min(bounds.maxX, double(OcclusionCuller::kWidth)))
        || std::ceil(std::max(bounds.minY, 0.0)) >= std::floor(std::min(bounds.maxY, double(OcclusionCuller::kHeight)))) {
        return true;
    }
    return !TestProjectedBounds(bounds, target.nearZ, target.farZ, target.depths);
}

/// faceMask で指定された箱の面だけを登録する。
void RasterBoxFaces(LazyBoxCorners& corners, uint8_t faceMask, const DepthTarget& target)
{
    // 各面を構成する 4 頂点の番号 (外側から見て時計回り)。
    constexpr std::array<std::array<size_t,4>,6> FACES{{
        {0,3,2,1},{4,5,6,7},{0,4,7,3},{1,2,6,5},{0,1,5,4},{3,7,6,2}}};
    const auto& points = corners.points;
    for (size_t index = 0; index < FACES.size(); ++index) {
        const auto& face = FACES[index];
        if (!(faceMask & (1u << index)) || !corners.Project(face[0]) || !corners.Project(face[2])) {
            continue;
        }
        const bool first = corners.Project(face[1]), second = corners.Project(face[3]);
        if (first && second && RasterProjectedPolygon(
            std::array{points[face[0]], points[face[1]], points[face[2]], points[face[3]]}, target)) {
            continue;
        }
        // 近面を越えた面や非凸面は、有効な元の三角形だけを登録する。
        if (first) {
            RasterProjectedPolygon(std::array{points[face[0]], points[face[1]], points[face[2]]}, target);
        }
        if (second) {
            RasterProjectedPolygon(std::array{points[face[0]], points[face[2]], points[face[3]]}, target);
        }
    }
}
} // namespace

void OcclusionCuller::RasterBox(const math::Vector3& low, const math::Vector3& high, uint8_t faceMask)
{
    // 箱 (low〜high の AABB) の指定した面を遮蔽物として登録する。faceMask の各ビットが 1 つの面 (Z-/Z+/X-/X+/Y-/Y+)。
    // すでに既存の遮蔽物に隠れている箱は、登録しても何も変わらないので、先に検査して省く。
    if (!m_valid || faceMask == 0) {
        return;
    }
    const DepthTarget target{m_nearZ, m_farZ, m_depth, m_hasDepth};
    LazyBoxCorners corners{low, high, m_view, m_proj, m_nearZ};
    if (IsBoxHiddenByDepth(corners, target)) {
        return;
    }
    RasterBoxFaces(corners, faceMask, target);
}

} // namespace fbzz::renderer
