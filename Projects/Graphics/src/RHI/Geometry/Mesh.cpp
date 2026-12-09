/// @file    Mesh.cpp
/// @brief   Mesh ユーティリティ関数。
/// @author  Hasegawa Jin
/// @date    2026-05-31
#include "Graphics/RHI/Geometry/Mesh.hpp"
#include <Graphics/RHI/Geometry/MeshletGeometry.hpp>
#include <cmath>
#include <limits>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <map>

namespace fbzz::renderer {
namespace {

// 影の範囲計算に使う入力が変わった回数。値が変わったら、影のキャッシュを作り直す必要がある。
std::atomic<uint64_t> shadowBoundsRevision{0};

/// @brief 辺ごとの共有数と向きの累計。
struct InteriorEdge {
    int count = 0;  ///< 辺を共有する面の数。
    int direction = 0;  ///< 辺の向きの累計。
};

/// @brief 内接球を求める作業の途中状態 (辺の共有表・半径・面の向き)。
struct InteriorScan {
    std::map<std::array<float, 3>, uint32_t> welded; ///< 位置が同じ頂点を 1 つにまとめる表。値は統合後の頂点番号。
    std::map<std::array<uint32_t, 2>, InteriorEdge> edges; ///< 辺ごとの共有数・向きの表。
    double radius = 0; ///< これまでに見つかった最小の距離 (内接球の半径の候補)。
    int orientation = 0; ///< 中心が面の表側 (1) か裏側 (-1) か。0 は未確定。
    double margin = 0; ///< 浮動小数点の誤差で内側の判定が崩れないための余裕。
};

/// @brief 三角形 1 枚の頂点を読み、外接球の内側か・有限かを確かめて、位置と統合後の頂点番号を返す。
bool ReadInteriorTriangle(const Mesh& mesh, size_t first, InteriorScan& scan,
                          std::array<math::Vector3, 3>& p, std::array<uint32_t, 3>& ids)
{
    const auto center = mesh.boundsCenter;
    for (size_t j = 0; j < 3; ++j) {
        const auto index = mesh.cpuIndices[first + j];
        if (index >= mesh.cpuVertices.size()) {
            return false;
        }
        p[j] = mesh.cpuVertices[index].position;
        if (!std::isfinite(p[j].x) || !std::isfinite(p[j].y) || !std::isfinite(p[j].z)) {
            return false;
        }
        // 頂点が外接球の外にあるのは不正。誤差ぶんだけ余裕を持たせて判定する。
        const double dx = double(p[j].x) - center.x, dy = double(p[j].y) - center.y, dz = double(p[j].z) - center.z;
        const double outer = double(mesh.boundsRadius) * (1.0 + 1.0e-6);
        if (dx*dx + dy*dy + dz*dz > outer*outer) {
            return false;
        }
        ids[j] = scan.welded.try_emplace({p[j].x, p[j].y, p[j].z}, static_cast<uint32_t>(scan.welded.size())).first->second;
    }
    return true;
}

/// @brief 三角形 1 枚について、中心との符号付き距離から向きの一致と半径の更新を行い、辺を記録する。成立しなければ false。
bool AccumulateInteriorFace(const Mesh& mesh, const std::array<math::Vector3, 3>& p,
                            const std::array<uint32_t, 3>& ids, InteriorScan& scan)
{
    const auto center = mesh.boundsCenter;
    // 三角形の法線 n (2 辺の外積) を求め、その長さが 0 なら潰れた三角形なので不成立。
    const std::array<double, 3> a{double(p[1].x) - p[0].x, double(p[1].y) - p[0].y, double(p[1].z) - p[0].z};
    const std::array<double, 3> b{double(p[2].x) - p[0].x, double(p[2].y) - p[0].y, double(p[2].z) - p[0].z};
    const std::array<double, 3> n{a[1]*b[2] - a[2]*b[1], a[2]*b[0] - a[0]*b[2], a[0]*b[1] - a[1]*b[0]};
    const double length = std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
    if (!std::isfinite(length) || length <= 0) {
        return false;
    }
    // 中心から三角形の平面までの符号付き距離。符号は、中心が面の表側にあるか裏側にあるかを表す。
    const double distance = (n[0]*(double(center.x) - p[0].x) + n[1]*(double(center.y) - p[0].y)
        + n[2]*(double(center.z) - p[0].z)) / length;
    if (!std::isfinite(distance) || std::abs(distance) <= scan.margin) {
        return false;
    }
    // すべての面で中心が同じ側にあることが、向きが揃っている条件。違えば不成立。
    const int faceOrientation = distance > 0 ? 1 : -1;
    if (scan.orientation != 0 && faceOrientation != scan.orientation) {
        return false;
    }
    scan.orientation = faceOrientation;
    // 一番近い面までの距離を、内接球の半径の候補として更新する。
    scan.radius = (std::min)(scan.radius, std::abs(distance));
    for (size_t j = 0; j < 3; ++j) {
        const auto from = ids[j], to = ids[(j + 1) % 3];
        if (from == to) {
            return false;
        }
        // 辺を端点の小さい番号順で記録する。3 枚以上の面が 1 辺を共有する (非多様体) なら不成立。向きは逆向き同士で打ち消し合うように数える。
        auto& edge = scan.edges[{(std::min)(from, to), (std::max)(from, to)}];
        if (++edge.count > 2) {
            return false;
        }
        edge.direction += from < to ? 1 : -1;
    }
    return true;
}

/// @note 中心を囲む、閉じて向きの揃った面は、中心から最も近い面の平面までの距離を半径とする球を、内側に含む。
/// @note 位置が完全に一致する頂点を同一視して、UV や法線の継ぎ目をつなぐ。欠けた面・裏返った面・潰れた面・3 枚以上が 1 辺を共有する面があれば、この証明は成立しない。
/// @see https://www.pbr-book.org/4ed/Shapes/Basic_Shape_Interface Closed surface orientation and intersection contracts.
// メッシュの「内接球」(確実にメッシュの内側に収まる球) の半径を求める。見つからなければ 0。
// 遮蔽物 (手前の物体の陰に隠れるものを判定する、遮る側) として使える形かの証明も兼ねる。
// 閉じていて、すべての面が中心に対して同じ向きで、面や辺に不正がない場合だけ、中心から一番近い面までの距離を半径とする。
float ComputeInteriorRadius(const Mesh& mesh)
{
    // 検査は三角形の数に比例して重いので、インデックス 6144 個 (2048 三角形) までの小さなメッシュに限る。
    constexpr size_t MAX_INDICES = 6144;
    if (mesh.isSkinned || !mesh.cpuSkinnedVertices.empty() || !mesh.morphTargets.empty()
        || mesh.cpuIndices.empty() || mesh.cpuIndices.size() > MAX_INDICES
        || mesh.cpuIndices.size() % 3 != 0 || mesh.indexCount != mesh.cpuIndices.size()) {
        return 0;
    }
    const auto center = mesh.boundsCenter;
    if (!std::isfinite(center.x) || !std::isfinite(center.y) || !std::isfinite(center.z)
        || !std::isfinite(mesh.boundsRadius) || mesh.boundsRadius <= 0) {
        return 0;
    }
    // 辺ごとに、ちょうど 2 枚の面が逆向きに共有していれば閉じた面と言える。半径には浮動小数点の誤差で内側の判定が崩れないよう、少しの余裕を持たせる。
    InteriorScan scan;
    scan.radius = mesh.boundsRadius;
    scan.margin = (std::max)(1.0, scan.radius) * 1.0e-5;
    // 三角形 1 枚ずつ検査する。
    for (size_t i = 0; i < mesh.cpuIndices.size(); i += 3) {
        std::array<math::Vector3, 3> p{};
        std::array<uint32_t, 3> ids{};
        if (!ReadInteriorTriangle(mesh, i, scan, p, ids) || !AccumulateInteriorFace(mesh, p, ids, scan)) {
            return 0;
        }
    }
    // すべての辺が、ちょうど 2 枚の面に逆向きで共有されていれば、閉じている。
    for (const auto& [key, edge] : scan.edges) {
        if (edge.count != 2 || edge.direction != 0) {
            return 0;
        }
    }
    return static_cast<float>((std::max)(0.0, scan.radius - scan.margin));
}

} // namespace

// 影の範囲計算の入力が変わった回数を返す。
uint64_t Mesh::ShadowBoundsRevision()
{
    return shadowBoundsRevision.load(std::memory_order_relaxed);
}

template<typename T>
// 値を代入する。影の計算に一度でも使われた値が変わるときは、変更回数を 1 進めて、影の再計算が必要だと知らせる。
const T& Mesh::ShadowInput::Assign(T& destination, const T& value)
{
    if (observed.load(std::memory_order_relaxed) && std::memcmp(&destination, &value, sizeof(T)) != 0) {
        shadowBoundsRevision.fetch_add(1, std::memory_order_relaxed);
    }
    destination = value;
    return destination;
}

// 影の入力 (中心・半径・スキニングの有無) をコピーする。変更の記録は Assign が行う。
Mesh::ShadowInput& Mesh::ShadowInput::operator=(const ShadowInput& other)
{
    Assign(center, other.center);
    Assign(radius, other.radius);
    Assign(isSkinned, other.isSkinned);
    return *this;
}

// スキニング (骨で変形するメッシュか) の有無を設定する。
bool Mesh::SetSkinned(bool value)
{
    return m_shadowInput.Assign(m_shadowInput.isSkinned, value);
}

// 境界球の中心を設定する。
const math::Vector3& Mesh::SetBoundsCenter(const math::Vector3& value)
{
    return m_shadowInput.Assign(m_shadowInput.center, value);
}

// 境界球の半径を設定する。
float Mesh::SetBoundsRadius(float value)
{
    return m_shadowInput.Assign(m_shadowInput.radius, value);
}

// CPU 側の形状データが変わったので、版番号とクラスター LOD (形状を塊に分けて詳細度を変える情報) を無効にする。
void Mesh::InvalidateCpuGeometry()
{
    m_cpuGeometryRevision = 0;
    m_clusterLod.reset();
}

// 頂点から、バウンディングボックス (AABB: 軸に平行な箱)・外接球・内接球を計算する。
void Mesh::ComputeBounds()
{
    // CPU 頂点配列 (スキンドメッシュ優先) から AABB と、中心からの最大距離 (球半径) を求める。
    // Frustum は外接球を使い、遮蔽物の登録には別途証明した内接球だけを使う。
    occlusionRadius = 0;

    const bool hasSkinned = !cpuSkinnedVertices.empty();
    const bool hasStatic  = !cpuVertices.empty();

    if (!hasSkinned && !hasStatic) {
        boundsCenter  = {};
        boundsRadius  = 0.0f;
        boundsExtents = {};
        return;
    }

    // 箱の最小・最大の隅を求めるため、最初は「最大の float」と「最小の float」から始め、頂点ごとに更新する。
    math::Vector3 vmin = {  std::numeric_limits<float>::max(),
                             std::numeric_limits<float>::max(),
                             std::numeric_limits<float>::max() };
    math::Vector3 vmax = { -std::numeric_limits<float>::max(),
                            -std::numeric_limits<float>::max(),
                            -std::numeric_limits<float>::max() };

    auto expand = [&](const math::Vector3& p) {
        if (p.x < vmin.x) {
            vmin.x = p.x;
        }
        if (p.y < vmin.y) {
            vmin.y = p.y;
        }
        if (p.z < vmin.z) {
            vmin.z = p.z;
        }
        if (p.x > vmax.x) {
            vmax.x = p.x;
        }
        if (p.y > vmax.y) {
            vmax.y = p.y;
        }
        if (p.z > vmax.z) {
            vmax.z = p.z;
        }
    };

    if (hasSkinned) {
        for (const auto& v : cpuSkinnedVertices) {
            expand(v.position);
        }
    } else {
        for (const auto& v : cpuVertices) {
            expand(v.position);
        }
    }

    // 箱の中心と半分の大きさ (extents) を求める。
    boundsCenter  = (vmin + vmax) * 0.5f;
    boundsExtents = (vmax - vmin) * 0.5f;

    // AABB 中心から最遠頂点までの距離を半径とする。
    // 箱の中心から最も遠い頂点までの距離が、外接球の半径。平方根は最後に 1 回だけ取れるよう、距離の 2 乗で比べる。
    float maxR2 = 0.0f;
    if (hasSkinned) {
        for (const auto& v : cpuSkinnedVertices) {
            const math::Vector3 d = v.position - boundsCenter;
            const float r2 = d.x*d.x + d.y*d.y + d.z*d.z;
            if (r2 > maxR2) {
                maxR2 = r2;
            }
        }
    } else {
        for (const auto& v : cpuVertices) {
            const math::Vector3 d = v.position - boundsCenter;
            const float r2 = d.x*d.x + d.y*d.y + d.z*d.z;
            if (r2 > maxR2) {
                maxR2 = r2;
            }
        }
    }
    boundsRadius = std::sqrt(maxR2);
    occlusionRadius = ComputeInteriorRadius(*this);
}

// ComputeBounds のうち、箱の大きさ (extents) と内接球だけを求める版。中心と半径はすでに決まっている場合に使う。
void Mesh::ComputeBoundsExtents()
{
    occlusionRadius = 0;
    const bool hasSkinned = !cpuSkinnedVertices.empty();
    const bool hasStatic  = !cpuVertices.empty();
    if (!hasSkinned && !hasStatic) {
        boundsExtents = {};
        return;
    }

    math::Vector3 vmin = {  std::numeric_limits<float>::max(),
                             std::numeric_limits<float>::max(),
                             std::numeric_limits<float>::max() };
    math::Vector3 vmax = { -std::numeric_limits<float>::max(),
                            -std::numeric_limits<float>::max(),
                            -std::numeric_limits<float>::max() };
    const auto expand = [&](const math::Vector3& p) {
        if (p.x < vmin.x) {
            vmin.x = p.x;
        }
        if (p.y < vmin.y) {
            vmin.y = p.y;
        }
        if (p.z < vmin.z) {
            vmin.z = p.z;
        }
        if (p.x > vmax.x) {
            vmax.x = p.x;
        }
        if (p.y > vmax.y) {
            vmax.y = p.y;
        }
        if (p.z > vmax.z) {
            vmax.z = p.z;
        }
    };
    if (hasSkinned) {
        for (const auto& v : cpuSkinnedVertices) {
            expand(v.position);
        }
    } else {
        for (const auto& v : cpuVertices) {
            expand(v.position);
        }
    }

    boundsExtents = (vmax - vmin) * 0.5f;
    occlusionRadius = ComputeInteriorRadius(*this);
}

// CPU 側の形状データを確定する。三角形が十分に多く、モーフがなければ、クラスター LOD (小さな塊 = クラスターに分けて遠くで荒くする仕組み) を作る。
// 最後に、形状が変わったことを他の部分が検知できるよう、版番号を新しくする。
void Mesh::PublishCpuGeometry()
{
    m_clusterLod.reset();
    if (morphTargets.empty() && cpuIndices.size() >= CLUSTER_MIN_TRIANGLES * 3u && cpuIndices.size() == indexCount) {
        MeshletClusterData clusters;
        const bool built = isSkinned
            ? cpuSkinnedVertices.size() == vertexCount && MeshletGeometryBuilder::BuildClusters(cpuSkinnedVertices, cpuIndices, clusters)
            : cpuVertices.size() == vertexCount && MeshletGeometryBuilder::BuildClusters(cpuVertices, cpuIndices, clusters);
        if (built) {
            m_clusterLod = std::make_shared<const MeshletClusterData>(std::move(clusters));
        }
    }
    static std::atomic<uint64_t> nextRevision{1};
    m_cpuGeometryRevision = nextRevision.fetch_add(1, std::memory_order_relaxed);
}

} // namespace fbzz::renderer
