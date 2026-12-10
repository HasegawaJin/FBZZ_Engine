/// @file    TerrainSurfaceQuery.cpp
/// @brief   World 鉛直線を Terrain local grid へ写し、通過 cell のみで三角形を照会する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <type_traits>
namespace fbzz::scene {
namespace {
math::Vector3 Divide(const math::Vector3& value, const math::Vector3& divisor)
{
    return {value.x / divisor.x, value.y / divisor.y, value.z / divisor.z};
}
bool Unit(const math::Vector3& value, math::Vector3& out)
{
    const double magnitude = (std::max)({std::abs(static_cast<double>(value.x)),
        std::abs(static_cast<double>(value.y)), std::abs(static_cast<double>(value.z))});
    if (!std::isfinite(magnitude) || magnitude == 0) {
        return false;
    }
    const double x = value.x / magnitude, y = value.y / magnitude, z = value.z / magnitude;
    const double length = std::sqrt(x * x + y * y + z * z);
    out = {static_cast<float>(x / length), static_cast<float>(y / length), static_cast<float>(z / length)};
    return math::IsFinite(out);
}
bool WorldNormal(const Transform& transform, const math::Vector3& normal, math::Vector3& out)
{
    const double x = static_cast<double>(normal.x) / transform.worldScale.x;
    const double y = static_cast<double>(normal.y) / transform.worldScale.y;
    const double z = static_cast<double>(normal.z) / transform.worldScale.z;
    const double magnitude = (std::max)({std::abs(x), std::abs(y), std::abs(z)});
    if (!std::isfinite(magnitude) || magnitude == 0) {
        return false;
    }
    // 法線は R*S^-1 で変換する。正負を含む非一様 scale でも接線と直交させる。
    /// @see https://pbr-book.org/4ed/Geometry_and_Transformations/Applying_Transformations#Normals PBRT 3.10.3 Normals。
    return Unit(transform.worldRotation * math::Vector3{static_cast<float>(x / magnitude),
        static_cast<float>(y / magnitude), static_cast<float>(z / magnitude)}, out);
}
bool ClipAxis(double origin, double direction, double upper, double& entry, double& exit)
{
    if (direction == 0) {
        return origin >= 0 && origin <= upper;
    }
    double first = -origin / direction, last = (upper - origin) / direction;
    if (first > last) {
        std::swap(first, last);
    }
    entry = (std::max)(entry, first);
    exit = (std::min)(exit, last);
    return entry <= exit;
}
/// @brief ローカルの交点の法線をワールドへ写し、有限な結果なら out へ確定する。
/// @param[in] worldPoint 結果のワールド位置。
bool Finish(const TerrainComponent& terrain, const Transform& transform, const math::Vector3& local,
    const math::Vector3& worldPoint, TerrainSurfaceSample& out)
{
    TerrainSurfaceSample sample{worldPoint, {}};
    if (!std::isfinite(worldPoint.y) || !math::IsFinite(local)
        || !TryTerrainNormalToWorld(transform, terrain.GetNormalAt(local.x, local.z), sample.normal)) {
        return false;
    }
    out = sample;
    return true;
}
}

bool TryTerrainNormalToWorld(const Transform& transform, const math::Vector3& localNormal, math::Vector3& out)
{
    const auto scale = transform.worldScale;
    const double rotationLength = transform.worldRotation.Length();
    if (!math::IsFinite(scale) || scale.x == 0 || scale.y == 0 || scale.z == 0 || !math::IsFinite(localNormal)
        || !std::isfinite(rotationLength) || std::abs(rotationLength - 1) > 0.001) {
        return false;
    }
    math::Vector3 normal;
    if (!WorldNormal(transform, localNormal, normal)) {
        return false;
    }
    out = normal;
    return true;
}

namespace {

/// @brief 高さ場への鉛直線の照会を、地形のローカル空間へ写した入力。
struct HeightfieldQuery {
    const TerrainComponent& terrain; ///< 照会する地形。
    const Transform& transform; ///< 地形のワールド変換。
    std::span<const TerrainHeightOverride> overrides; ///< 保存前の高さの編集。昇順の添字で並ぶ。空なら使わない。
    float worldX = 0; ///< 照会するワールドの X。
    float worldZ = 0; ///< 照会するワールドの Z。
    std::size_t columns = 0; ///< 頂点の列数。
    double width = 0; ///< 高さ場のローカルの X 方向の幅。
    double depth = 0; ///< 高さ場のローカルの Z 方向の奥行き。
    math::Vector3 origin; ///< ローカル空間での鉛直線の原点。
    math::Vector3 direction; ///< ローカル空間での下向きの方向。

    /// @brief ローカル座標の値を含むセルの番号を、0 から cells - 1 の範囲で返す。
    [[nodiscard]] int CellAt(double value, int cells) const
    {
        return (std::clamp)(static_cast<int>(std::floor(value / terrain.cellSize)), 0, cells - 1);
    }

    /// @brief ローカル座標の値がセルの境界上にあるかを返す。
    [[nodiscard]] bool IsEdge(double value) const
    {
        return std::abs(value / terrain.cellSize - std::round(value / terrain.cellSize)) <= 0.000001;
    }

    /// @brief セルが範囲内で、穴でないかを返す。
    [[nodiscard]] bool AvailableCell(int x, int z) const
    {
        return x >= 0 && z >= 0 && x < terrain.columns - 1 && z < terrain.rows - 1 && !terrain.IsHoleCell(x, z);
    }

    /// @brief 頂点の高さを返す。編集があればそれを反映する。
    [[nodiscard]] float Height(int x, int z) const
    {
        const auto index = static_cast<std::size_t>(z) * columns + x;
        if (overrides.empty()) {
            return terrain.heightData[index] * terrain.maxHeight;
        }
        const auto edit = std::lower_bound(overrides.begin(), overrides.end(), index,
            [](const auto& value, std::size_t target) { return value.index < target; });
        return (edit != overrides.end() && edit->index == index ? edit->normalizedHeight : terrain.heightData[index]) * terrain.maxHeight;
    }

    /// @brief セルの頂点のローカル位置を返す。
    [[nodiscard]] math::Vector3 Vertex(int vx, int vz) const
    {
        return math::Vector3{vx * terrain.cellSize, Height(vx, vz), vz * terrain.cellSize};
    }

    /// @brief ワールドの照会位置と下向きの方向を、地形のローカル空間へ変換して設定する。
    /// @return 座標や変換が有限でなければ false。
    bool MapToLocal()
    {
        const auto scale = transform.worldScale;
        const auto inverseRotation = transform.worldRotation.Inverse();
        origin = Divide(inverseRotation * (math::Vector3{worldX, 0, worldZ} - transform.worldPosition), scale);
        direction = Divide(inverseRotation * math::Vector3{0, -1, 0}, scale);
        return math::IsFinite(origin) && math::IsFinite(direction);
    }
};

/// @brief ワールド鉛直線をローカルへ写せるように、座標と可逆な TRS を検証する。
bool ValidHeightfieldTransform(const Transform& transform, float worldX, float worldZ)
{
    const auto scale = transform.worldScale;
    const double rotationLength = transform.worldRotation.Length();
    if (!std::isfinite(worldX) || !std::isfinite(worldZ) || !math::IsFinite(transform.worldPosition)) {
        return false;
    }
    if (!math::IsFinite(scale) || scale.x == 0 || scale.y == 0 || scale.z == 0) {
        return false;
    }
    return std::isfinite(rotationLength) && std::abs(rotationLength - 1) <= 0.001;
}

/// @brief 高さ場は各軸に最低 1 セル必要。頂点数の積を求める前にサイズの上限を確認し、配列の大きさを照合する。
bool ValidHeightfieldData(const TerrainComponent& terrain)
{
    if (terrain.columns < 2 || terrain.rows < 2) {
        return false;
    }
    if (!std::isfinite(terrain.cellSize) || terrain.cellSize <= 0 || !std::isfinite(terrain.maxHeight)) {
        return false;
    }
    const std::size_t columns = static_cast<std::size_t>(terrain.columns);
    const std::size_t rows = static_cast<std::size_t>(terrain.rows);
    if (rows > std::numeric_limits<std::size_t>::max() / columns) {
        return false;
    }
    if (terrain.heightData.size() != columns * rows) {
        return false;
    }
    return terrain.holeData.empty() || terrain.holeData.size() == (columns - 1) * (rows - 1);
}

/// @brief 位置がセル境界上なら、隣のセルも含めて 1 つでも有効なセルがあるかを調べる。
bool AnyAvailableCellAt(const HeightfieldQuery& query, int x, int z)
{
    bool present = query.AvailableCell(x, z);
    const bool edgeX = query.IsEdge(query.origin.x);
    const bool edgeZ = query.IsEdge(query.origin.z);
    if (edgeX) {
        present |= query.AvailableCell(x - 1, z);
    }
    if (edgeZ) {
        present |= query.AvailableCell(x, z - 1);
    }
    if (edgeX && edgeZ) {
        present |= query.AvailableCell(x - 1, z - 1);
    }
    return present;
}

/// @brief 位置の 1 セルの高さを補間する。編集差分が無ければ基本の高さデータで、あればそれを反映して補間する。
float InterpolateHeightAt(const HeightfieldQuery& query, int x, int z)
{
    const auto& origin = query.origin;
    if (query.overrides.empty()) {
        return query.terrain.GetHeightAt(origin.x, origin.z);
    }
    const float fx = origin.x / query.terrain.cellSize - static_cast<float>(x);
    const float fz = origin.z / query.terrain.cellSize - static_cast<float>(z);
    const float h10 = query.Height(x + 1, z), h01 = query.Height(x, z + 1);
    if (fx + fz <= 1.0f) {
        const float h00 = query.Height(x, z);
        return h00 + fx * (h10 - h00) + fz * (h01 - h00);
    }
    return h10 * (1.0f - fz) + h01 * (1.0f - fx) + query.Height(x + 1, z + 1) * (fx + fz - 1.0f);
}

/// @brief 方向が真下なら、位置の 1 セルだけを調べて高さを補間し、結果を確定する。
bool SampleVerticalHeightfield(const HeightfieldQuery& query, TerrainSurfaceSample& out)
{
    const auto& origin = query.origin;
    const auto& terrain = query.terrain;
    if (origin.x < 0 || origin.z < 0 || origin.x > query.width || origin.z > query.depth) {
        return false;
    }
    const int x = query.CellAt(origin.x, terrain.columns - 1), z = query.CellAt(origin.z, terrain.rows - 1);
    if (!AnyAvailableCellAt(query, x, z)) {
        return false;
    }
    // ローカルの交点をワールドへ戻して、結果を確定する。
    const math::Vector3 local{origin.x, InterpolateHeightAt(query, x, z), origin.z};
    const auto scale = query.transform.worldScale;
    const auto world = query.transform.worldPosition + query.transform.worldRotation * math::Vector3{
        local.x * scale.x, local.y * scale.y, local.z * scale.z};
    return Finish(terrain, query.transform, local, {query.worldX, world.y, query.worldZ}, out);
}

/// @brief 傾いた方向の直線が通るセルを順に調べ、最初の交点を最上面として返す。
/// @see https://www.eecs.yorku.ca/~amana/research/ Amanatides/Woo, A Fast Voxel Traversal Algorithm for Ray Tracing (1987)。
class HeightfieldTraversal {
public:
    /// @param[in] query ローカル空間へ写した照会。
    /// @param[in] unitDirection 正規化したローカルの方向。
    /// @param[in] directionLength 方向の長さ。交点の距離をパラメーターへ直すのに使う。
    /// @param[in] entry 直線が高さ場の範囲へ入るパラメーター。
    /// @param[in] exit 直線が高さ場の範囲から出るパラメーター。
    HeightfieldTraversal(const HeightfieldQuery& query, const math::Vector3& unitDirection,
        double directionLength, double entry, double exit)
        : m_query(query), m_directionLength(directionLength), m_exit(exit), m_current(entry),
          m_down{query.origin - unitDirection, unitDirection}, m_up{query.origin + unitDirection, -unitDirection}
    {
        // m_down / m_up は正逆 2 本の重なる ray で無限鉛直線を表す。surface が基準 worldY=0 と一致しても Ray の t>epsilon 条件を満たす。
        const auto& origin = query.origin;
        const auto& direction = query.direction;
        // 切り取った区間の始点セルと、セル境界を進む歩幅を決める。
        m_x = query.CellAt((std::clamp)(origin.x + direction.x * entry, 0.0, query.width), query.terrain.columns - 1);
        m_z = query.CellAt((std::clamp)(origin.z + direction.z * entry, 0.0, query.depth), query.terrain.rows - 1);
        m_stepX = direction.x > 0 ? 1 : -1;
        m_stepZ = direction.z > 0 ? 1 : -1;
    }

    /// @brief 2D 格子の次境界だけを更新する DDA で、通過セルを順に検査し、最初の交点で結果を確定する。
    bool Run(TerrainSurfaceSample& out)
    {
        const auto& terrain = m_query.terrain;
        while (m_x >= 0 && m_z >= 0 && m_x < terrain.columns - 1 && m_z < terrain.rows - 1 && m_current <= m_exit) {
            const double crossX = NextX(), crossZ = NextZ();
            m_next = (std::min)({crossX, crossZ, m_exit});
            m_tolerance = 0.00001 * (1 + (std::max)(std::abs(m_current), std::abs(m_next)));
            m_nearest = std::numeric_limits<double>::infinity();
            VisitNearbyCells(crossX, crossZ);
            // 交点が見つかったら、ワールド座標へ戻して終了する。
            if (std::isfinite(m_nearest)) {
                return FinishHit(out);
            }
            if (m_next >= m_exit) {
                break;
            }
            // 次の境界を越える側へセルを 1 つ進める。
            if (crossX <= crossZ) {
                m_x += m_stepX;
            }
            if (crossZ <= crossX) {
                m_z += m_stepZ;
            }
            m_current = m_next;
        }
        return false;
    }

private:
    /// @brief X 方向の次のセル境界までのパラメーターを返す。
    [[nodiscard]] double NextX() const
    {
        const auto& direction = m_query.direction;
        return direction.x == 0 ? std::numeric_limits<double>::infinity()
                                : ((m_x + (m_stepX > 0 ? 1 : 0)) * static_cast<double>(m_query.terrain.cellSize) - m_query.origin.x) / direction.x;
    }

    /// @brief Z 方向の次のセル境界までのパラメーターを返す。
    [[nodiscard]] double NextZ() const
    {
        const auto& direction = m_query.direction;
        return direction.z == 0 ? std::numeric_limits<double>::infinity()
                                : ((m_z + (m_stepZ > 0 ? 1 : 0)) * static_cast<double>(m_query.terrain.cellSize) - m_query.origin.z) / direction.z;
    }

    /// @brief 三角形と下向きの線を交差させ、現在の区間に入る最も上の交点を残す。
    void IntersectTriangle(const math::Vector3& a, const math::Vector3& b, const math::Vector3& c)
    {
        float distance = 0;
        if (m_down.IntersectTriangle(a, b, c, distance)) {
            const double parameter = (distance - 1.0) / m_directionLength;
            if (parameter >= m_current - m_tolerance && parameter <= m_next + m_tolerance) {
                m_nearest = (std::min)(m_nearest, parameter);
            }
        }
        if (m_up.IntersectTriangle(a, b, c, distance)) {
            const double parameter = (1.0 - distance) / m_directionLength;
            if (parameter >= m_current - m_tolerance && parameter <= m_next + m_tolerance) {
                m_nearest = (std::min)(m_nearest, parameter);
            }
        }
    }

    /// @brief 1 セルの 2 枚の三角形と下向きの線を交差させる。
    void VisitCell(int cellX, int cellZ)
    {
        if (!m_query.AvailableCell(cellX, cellZ)) {
            return;
        }
        const auto v00 = m_query.Vertex(cellX, cellZ), v10 = m_query.Vertex(cellX + 1, cellZ);
        const auto v01 = m_query.Vertex(cellX, cellZ + 1), v11 = m_query.Vertex(cellX + 1, cellZ + 1);
        if (!math::IsFinite(v00) || !math::IsFinite(v10) || !math::IsFinite(v01) || !math::IsFinite(v11)) {
            return;
        }
        IntersectTriangle(v00, v01, v10);
        IntersectTriangle(v10, v01, v11);
    }

    /// @brief 現在のセルと、境界に接している隣のセルを調べる。
    void VisitNearbyCells(double crossX, double crossZ)
    {
        const auto& origin = m_query.origin;
        const auto& direction = m_query.direction;
        VisitCell(m_x, m_z);
        if (direction.x == 0 && m_query.IsEdge(origin.x)) {
            VisitCell(m_x - 1, m_z);
        }
        if (direction.z == 0 && m_query.IsEdge(origin.z)) {
            VisitCell(m_x, m_z - 1);
        }
        if (crossX == crossZ && crossX <= m_exit) {
            VisitCell(m_x + m_stepX, m_z);
            VisitCell(m_x, m_z + m_stepZ);
        }
    }

    /// @brief 見つけた交点のローカル位置を求め、ワールドの結果として確定する。
    bool FinishHit(TerrainSurfaceSample& out) const
    {
        const auto& origin = m_query.origin;
        const auto& direction = m_query.direction;
        const math::Vector3 local{static_cast<float>((std::clamp)(origin.x + direction.x * m_nearest, 0.0, m_query.width)),
            static_cast<float>(origin.y + direction.y * m_nearest), static_cast<float>((std::clamp)(origin.z + direction.z * m_nearest, 0.0, m_query.depth))};
        return Finish(m_query.terrain, m_query.transform, local,
            {m_query.worldX, static_cast<float>(-m_nearest), m_query.worldZ}, out);
    }

    const HeightfieldQuery& m_query; ///< ローカル空間へ写した照会。
    double m_directionLength; ///< ローカルの方向の長さ。
    double m_exit; ///< 直線が高さ場の範囲から出るパラメーター。
    double m_current; ///< 現在のセルへ入るパラメーター。
    double m_next = 0; ///< 現在のセルから出るパラメーター。
    double m_tolerance = 0; ///< 区間の端での判定の許容量。
    double m_nearest = 0; ///< 現在のセルで見つけた最も近い交点のパラメーター。
    math::Ray m_down; ///< 下向きの半直線。
    math::Ray m_up; ///< 上向きの半直線。
    int m_x = 0; ///< 現在のセルの X。
    int m_z = 0; ///< 現在のセルの Z。
    int m_stepX = 1; ///< X 方向へ進む向き。
    int m_stepZ = 1; ///< Z 方向へ進む向き。
};

/// @brief 傾いた方向では、直線を高さ場の範囲で切り取って入口と出口を求め、通過セルを調べる。
bool SampleSlantedHeightfield(const HeightfieldQuery& query, TerrainSurfaceSample& out)
{
    const auto& origin = query.origin;
    const auto& direction = query.direction;
    double entry = -std::numeric_limits<double>::infinity(), exit = std::numeric_limits<double>::infinity();
    if (!ClipAxis(origin.x, direction.x, query.width, entry, exit)
        || !ClipAxis(origin.z, direction.z, query.depth, entry, exit) || !std::isfinite(entry) || !std::isfinite(exit)) {
        return false;
    }
    math::Vector3 unitDirection;
    if (!Unit(direction, unitDirection)) {
        return false;
    }
    const double directionLength = std::sqrt(static_cast<double>(direction.x) * direction.x
        + static_cast<double>(direction.y) * direction.y + static_cast<double>(direction.z) * direction.z);
    HeightfieldTraversal traversal(query, unitDirection, directionLength, entry, exit);
    return traversal.Run(out);
}

} // namespace

/// @brief ワールド鉛直線を高さ場へ照会する。真下ならセルを 1 つ、傾いていれば通過セルを調べる。
static bool TrySampleHeightfieldWorld(const TerrainComponent& terrain, const Transform& transform,
    float worldX, float worldZ, TerrainSurfaceSample& out, std::span<const TerrainHeightOverride> overrides)
{
    // ワールド鉛直線をローカルへ写せるように、座標と可逆な TRS を検証する。
    if (!ValidHeightfieldTransform(transform, worldX, worldZ) || !ValidHeightfieldData(terrain)) {
        return false;
    }
    // 高さ場のローカル範囲と、照会する鉛直線の原点・方向を求める。
    HeightfieldQuery query{terrain, transform, overrides, worldX, worldZ};
    query.columns = static_cast<std::size_t>(terrain.columns);
    query.width = (query.columns - 1) * static_cast<double>(terrain.cellSize);
    query.depth = (static_cast<std::size_t>(terrain.rows) - 1) * static_cast<double>(terrain.cellSize);
    if (!std::isfinite(query.width) || !std::isfinite(query.depth) || !query.MapToLocal()) {
        return false;
    }
    if (query.direction.x == 0 && query.direction.z == 0) {
        return SampleVerticalHeightfield(query, out);
    }
    return SampleSlantedHeightfield(query, out);
}

namespace {
enum class SurfaceSelection { TOP, FLOOR, CEILING };
math::Vector3 SurfaceWorldPoint(const Transform& transform, const math::Vector3& local)
{
    const auto scale = transform.worldScale;
    return transform.worldPosition + transform.worldRotation * math::Vector3{local.x * scale.x, local.y * scale.y, local.z * scale.z};
}
constexpr size_t SURFACE_VERTEX_SCRATCH_CAPACITY = 512;
struct SurfaceVertexScratch {
    std::array<math::Vector3, SURFACE_VERTEX_SCRATCH_CAPACITY> worldPositions;
    std::array<bool, SURFACE_VERTEX_SCRATCH_CAPACITY> transformed{};
    bool busy = false;
};
/// @note スレッドごとに数値のみ保持する。各照会でフラグを初期化し、再入した照会ではスカラー経路を使う。
class SurfaceVertexScratchLease {
public:
    explicit SurfaceVertexScratchLease(size_t vertexCount)
    {
        if (vertexCount == 0 || vertexCount > SURFACE_VERTEX_SCRATCH_CAPACITY) {
            return;
        }
        thread_local SurfaceVertexScratch scratch;
        if (scratch.busy) {
            return;
        }
        scratch.busy = true;
        m_scratch = &scratch;
    }
    ~SurfaceVertexScratchLease()
    {
        if (!m_scratch) {
            return;
        }
        m_scratch->transformed.fill(false);
        m_scratch->busy = false;
    }
    SurfaceVertexScratchLease(const SurfaceVertexScratchLease&) = delete;
    SurfaceVertexScratchLease& operator=(const SurfaceVertexScratchLease&) = delete;
    SurfaceVertexScratch* Get() const { return m_scratch; }

private:
    SurfaceVertexScratch* m_scratch = nullptr;
};
struct SurfaceTriangleProjection {
    math::Vector3 origin;
    float heightDifferenceB = 0, heightDifferenceC = 0;
    double ax = 0, az = 0, bx = 0, bz = 0, determinant = 0;
    bool usable = false;
};
SurfaceTriangleProjection PrepareProjection(const math::Vector3& wa, const math::Vector3& wb, const math::Vector3& wc)
{
    SurfaceTriangleProjection projection;
    if (!math::IsFinite(wa) || !math::IsFinite(wb) || !math::IsFinite(wc)) {
        return projection;
    }
    projection.ax = static_cast<double>(wb.x) - wa.x;
    projection.az = static_cast<double>(wb.z) - wa.z;
    projection.bx = static_cast<double>(wc.x) - wa.x;
    projection.bz = static_cast<double>(wc.z) - wa.z;
    projection.determinant = projection.ax * projection.bz - projection.az * projection.bx;
    if (std::abs(projection.determinant) <= 1e-12) {
        return projection;
    }
    projection.origin = wa;
    // 重心座標の倍精度乗算の前に、元の単精度減算を行う。
    projection.heightDifferenceB = wb.y - wa.y;
    projection.heightDifferenceC = wc.y - wa.y;
    projection.usable = true;
    return projection;
}
/// @brief 三角形の 3 頂点。ローカル空間かワールド空間かは使う側で決まる。
struct SurfaceTriangle {
    math::Vector3 a; ///< 1 つ目の頂点。
    math::Vector3 b; ///< 2 つ目の頂点。
    math::Vector3 c; ///< 3 つ目の頂点。
};
/// @brief 照会するワールドの鉛直線の XZ 位置。
struct VerticalLine {
    float x = 0; ///< ワールドの X。
    float z = 0; ///< ワールドの Z。
};
/// @note ワールドの無限鉛直線と三角形の交差を、投影面の重心座標で求める。t=0 も有効な接触とする。
/// @param[in] local ローカル空間の三角形。法線の計算に使う。
bool VerticalProjectedTriangle(const Transform& transform, const SurfaceTriangle& local,
    const SurfaceTriangleProjection& projection, const VerticalLine& line, TerrainSurfaceSample& out)
{
    if (!projection.usable) {
        return false;
    }
    const double px = static_cast<double>(line.x) - projection.origin.x;
    const double pz = static_cast<double>(line.z) - projection.origin.z;
    const double u = (px * projection.bz - pz * projection.bx) / projection.determinant;
    const double v = (projection.ax * pz - projection.az * px) / projection.determinant;
    if (u < -1e-6 || v < -1e-6 || u + v > 1.0 + 1e-6) {
        return false;
    }
    TerrainSurfaceSample sample;
    sample.position = {line.x, static_cast<float>(projection.origin.y + u * projection.heightDifferenceB
        + v * projection.heightDifferenceC), line.z};
    if (!std::isfinite(sample.position.y)
        || !TryTerrainNormalToWorld(transform, math::Vector3::Cross(local.b - local.a, local.c - local.a), sample.normal)) {
        return false;
    }
    out = sample;
    return true;
}
/// @brief ローカルの三角形をワールドへ写してから、鉛直線との交差を求める。
bool VerticalTriangle(const Transform& transform, const SurfaceTriangle& local,
    const VerticalLine& line, TerrainSurfaceSample& out)
{
    const auto projection = PrepareProjection(SurfaceWorldPoint(transform, local.a),
        SurfaceWorldPoint(transform, local.b), SurfaceWorldPoint(transform, local.c));
    return VerticalProjectedTriangle(transform, local, projection, line, out);
}
constexpr size_t SURFACE_PREPARED_INDEX_CAPACITY = 2048;
constexpr size_t SURFACE_PREPARED_TRIANGLE_CAPACITY = SURFACE_PREPARED_INDEX_CAPACITY / 3;
enum class SurfacePreparation { PREPARED, FALLBACK, INVALID };
/// @note キーには x/y/z の単精度浮動小数点のビットだけを格納する。型のレイアウトが変わってもパディングを含めない。
static_assert(std::is_standard_layout_v<math::Vector3> && std::is_trivially_copyable_v<math::Vector3>
    && sizeof(math::Vector3) == 3 * sizeof(float)
    && offsetof(math::Vector3, x) == 0 && offsetof(math::Vector3, y) == sizeof(float)
    && offsetof(math::Vector3, z) == 2 * sizeof(float));
constexpr size_t SURFACE_PROJECTION_BLOCK_SIZE = 16;
constexpr size_t SURFACE_PROJECTION_BLOCK_COUNT =
    (SURFACE_PREPARED_TRIANGLE_CAPACITY + SURFACE_PROJECTION_BLOCK_SIZE - 1) / SURFACE_PROJECTION_BLOCK_SIZE;
/// @note 境界を広めに取る。投影が確定できないブロックは元の順序のまま全件を検索する。
struct SurfaceProjectionBlock {
    double minimumX = std::numeric_limits<double>::infinity(), maximumX = -std::numeric_limits<double>::infinity();
    double minimumZ = std::numeric_limits<double>::infinity(), maximumZ = -std::numeric_limits<double>::infinity();
    bool bounded = true;
    void Include(const SurfaceTriangleProjection& projection)
    {
        if (!projection.usable || !bounded) {
            return;
        }
        const double edge = (std::max)({std::abs(projection.ax), std::abs(projection.az),
            std::abs(projection.bx), std::abs(projection.bz)});
        // |det|>=1e-6*edge^2 では、倍精度評価の誤差は半径 8*edge に含めた余裕より十分小さい。
        /// @see Docs/design/script-dispatch-workspaces.md Projected-surface conservative rejection.
        if (std::abs(projection.determinant) < 1e-6 * edge * edge) {
            bounded = false;
            return;
        }
        const double radius = 8 * edge;
        minimumX = (std::min)(minimumX, std::nextafter(projection.origin.x - radius, -std::numeric_limits<double>::infinity()));
        maximumX = (std::max)(maximumX, std::nextafter(projection.origin.x + radius, std::numeric_limits<double>::infinity()));
        minimumZ = (std::min)(minimumZ, std::nextafter(projection.origin.z - radius, -std::numeric_limits<double>::infinity()));
        maximumZ = (std::max)(maximumZ, std::nextafter(projection.origin.z + radius, std::numeric_limits<double>::infinity()));
    }
    bool Rejects(float worldX, float worldZ) const
    {
        return bounded && (worldX < minimumX || worldX > maximumX || worldZ < minimumZ || worldZ > maximumZ);
    }
};
struct PreparedSurfaceEntry {
    std::array<math::Vector3, SURFACE_VERTEX_SCRATCH_CAPACITY> localPositions;
    std::array<uint32_t, SURFACE_PREPARED_INDEX_CAPACITY> indices;
    std::array<SurfaceTriangleProjection, SURFACE_PREPARED_TRIANGLE_CAPACITY> projections;
    std::array<SurfaceProjectionBlock, SURFACE_PROJECTION_BLOCK_COUNT> projectionBlocks;
    std::array<uint32_t, 10> transformBits{};
    size_t vertexCount = 0, indexCount = 0;
    bool validated = false, prepared = false, busy = false;
};
/// @note スレッドごとに数値だけを 1 件保持する。入力ポインター、リビジョン、シーンの識別は呼び出しを越えて保持しない。
class PreparedSurfaceLease {
public:
    explicit PreparedSurfaceLease(bool eligible)
    {
        if (!eligible) {
            return;
        }
        thread_local PreparedSurfaceEntry entry;
        if (entry.busy) {
            return;
        }
        entry.busy = true;
        m_entry = &entry;
    }
    ~PreparedSurfaceLease()
    {
        if (m_entry) {
            m_entry->busy = false;
        }
    }
    PreparedSurfaceLease(const PreparedSurfaceLease&) = delete;
    PreparedSurfaceLease& operator=(const PreparedSurfaceLease&) = delete;
    PreparedSurfaceEntry* Get() const { return m_entry; }

private:
    PreparedSurfaceEntry* m_entry = nullptr;
};
bool CanPrepareSurface(const TerrainComponent& terrain)
{
    return !terrain.surfacePositions.empty() && !terrain.surfaceIndices.empty()
        && terrain.surfacePositions.size() <= SURFACE_VERTEX_SCRATCH_CAPACITY
        && terrain.surfaceIndices.size() <= SURFACE_PREPARED_INDEX_CAPACITY;
}
bool GeometryMatches(const PreparedSurfaceEntry& entry, const TerrainComponent& terrain)
{
    return entry.validated && entry.vertexCount == terrain.surfacePositions.size()
        && entry.indexCount == terrain.surfaceIndices.size()
        && std::memcmp(entry.localPositions.data(), terrain.surfacePositions.data(),
            entry.vertexCount * sizeof(math::Vector3)) == 0
        && std::memcmp(entry.indices.data(), terrain.surfaceIndices.data(), entry.indexCount * sizeof(uint32_t)) == 0;
}
void StoreValidatedGeometry(PreparedSurfaceEntry& entry, const TerrainComponent& terrain)
{
    entry.validated = false;
    entry.prepared = false;
    entry.vertexCount = terrain.surfacePositions.size();
    entry.indexCount = terrain.surfaceIndices.size();
    std::memcpy(entry.localPositions.data(), terrain.surfacePositions.data(), entry.vertexCount * sizeof(math::Vector3));
    std::memcpy(entry.indices.data(), terrain.surfaceIndices.data(), entry.indexCount * sizeof(uint32_t));
    entry.validated = true;
}
bool ValidateSurfaceGeometryCached(const TerrainComponent& terrain)
{
    PreparedSurfaceLease lease(CanPrepareSurface(terrain));
    auto* entry = lease.Get();
    if (entry && GeometryMatches(*entry, terrain)) {
        return true;
    }
    if (!IsValidTerrainSurfaceGeometry(terrain.surfacePositions, terrain.surfaceIndices)) {
        return false;
    }
    if (entry) {
        StoreValidatedGeometry(*entry, terrain);
    }
    return true;
}
std::array<uint32_t, 10> TransformBits(const Transform& transform)
{
    return {std::bit_cast<uint32_t>(transform.worldPosition.x), std::bit_cast<uint32_t>(transform.worldPosition.y),
        std::bit_cast<uint32_t>(transform.worldPosition.z), std::bit_cast<uint32_t>(transform.worldRotation.x),
        std::bit_cast<uint32_t>(transform.worldRotation.y), std::bit_cast<uint32_t>(transform.worldRotation.z),
        std::bit_cast<uint32_t>(transform.worldRotation.w), std::bit_cast<uint32_t>(transform.worldScale.x),
        std::bit_cast<uint32_t>(transform.worldScale.y), std::bit_cast<uint32_t>(transform.worldScale.z)};
}
SurfacePreparation PrepareSurface(PreparedSurfaceEntry& entry, const TerrainComponent& terrain, const Transform& transform)
{
    if (!GeometryMatches(entry, terrain)) {
        // 高さ場の報告処理は入力を変えたり、再入照会でこの項目を置き換えたりできる。無効なインデックスを代替経路に渡さない。
        if (!IsValidTerrainSurfaceGeometry(terrain.surfacePositions, terrain.surfaceIndices)) {
            return SurfacePreparation::INVALID;
        }
        StoreValidatedGeometry(entry, terrain);
    }
    const auto transformBits = TransformBits(transform);
    if (entry.prepared && entry.transformBits == transformBits) {
        FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::CachedProjection");
        return SurfacePreparation::PREPARED;
    }
    FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::RebuildProjection");
    entry.prepared = false;
    SurfaceVertexScratchLease lease(terrain.surfacePositions.size());
    auto* scratch = lease.Get();
    if (!scratch) {
        return SurfacePreparation::FALLBACK;
    }
    const auto worldPoint = [&](uint32_t index) -> const math::Vector3& {
        if (!scratch->transformed[index]) {
            scratch->worldPositions[index] = SurfaceWorldPoint(transform, terrain.surfacePositions[index]);
            scratch->transformed[index] = true;
        }
        return scratch->worldPositions[index];
    };
    entry.projectionBlocks.fill({});
    for (size_t i = 0; i < terrain.surfaceIndices.size(); i += 3) {
        const auto& wa = worldPoint(terrain.surfaceIndices[i]);
        const auto& wb = worldPoint(terrain.surfaceIndices[i + 1]);
        const auto& wc = worldPoint(terrain.surfaceIndices[i + 2]);
        entry.projections[i / 3] = PrepareProjection(wa, wb, wc);
        entry.projectionBlocks[i / (3 * SURFACE_PROJECTION_BLOCK_SIZE)].Include(entry.projections[i / 3]);
    }
    entry.transformBits = transformBits;
    entry.prepared = true;
    return SurfacePreparation::PREPARED;
}
/// @brief 面の照会の入力。基準の高さからの探索の向きと範囲を持つ。
struct SurfaceQuery {
    const TerrainComponent& terrain; ///< 照会する地形。
    const Transform& transform; ///< 地形のワールド変換。
    const math::Vector3& reference; ///< 照会の基準位置。XZ は鉛直線の位置、Y は床と天井を探す基準の高さ。
    float maxDistance = 0; ///< 床と天井を探す最大の距離。
    SurfaceSelection selection = SurfaceSelection::TOP; ///< どの面を選ぶか。
    std::span<const TerrainHeightOverride> overrides; ///< 保存前の高さの編集。空なら使わない。

    /// @brief 基準位置の鉛直線の XZ 位置を返す。
    [[nodiscard]] VerticalLine Line() const { return {reference.x, reference.z}; }
};

/// @brief 条件を満たす候補のうち、選んだ面の向きで最も良いものを残す。
struct SurfaceBest {
    const SurfaceQuery& query; ///< 照会の入力。
    bool found = false; ///< 候補を 1 つでも受け入れたか。
    TerrainSurfaceSample best; ///< これまでの最良の候補。

    /// @brief 候補が床・天井の範囲と向きの条件を満たせば、より良いときに最良として残す。
    void Accept(const TerrainSurfaceSample& sample)
    {
        const double delta = static_cast<double>(sample.position.y) - query.reference.y;
        const auto selection = query.selection;
        if (selection == SurfaceSelection::FLOOR && (sample.normal.y <= 0.0001f || delta > 1e-5 || -delta > query.maxDistance)) {
            return;
        }
        if (selection == SurfaceSelection::CEILING && (sample.normal.y >= -0.0001f || delta < -1e-5 || delta > query.maxDistance)) {
            return;
        }
        const bool nearer = selection == SurfaceSelection::CEILING ? sample.position.y < best.position.y : sample.position.y > best.position.y;
        if (!found || nearer) {
            best = sample;
            found = true;
        }
    }
};

/// @brief 回転した高さ場で、ワールドの鉛直線と複数回交差し得る全セルの三角形を調べる。床と天井を選べるよう候補を全て受け入れる。
void CollectRotatedHeightfieldHits(const SurfaceQuery& query, SurfaceBest& best)
{
    const auto& terrain = query.terrain;
    const auto vertex = [&](int x, int z) { return math::Vector3{x * terrain.cellSize,
                                                terrain.heightData[static_cast<size_t>(z) * terrain.columns + x] * terrain.maxHeight, z * terrain.cellSize}; };
    for (int z = 0; z < terrain.rows - 1; ++z) for (int x = 0; x < terrain.columns - 1; ++x) {
        if (terrain.IsHoleCell(x, z)) {
            continue;
        }
        const auto a = vertex(x, z), b = vertex(x, z + 1), c = vertex(x + 1, z), d = vertex(x + 1, z + 1);
        TerrainSurfaceSample sample;
        if (VerticalTriangle(query.transform, {a, b, c}, query.Line(), sample)) {
            best.Accept(sample);
        }
        if (VerticalTriangle(query.transform, {c, b, d}, query.Line(), sample)) {
            best.Accept(sample);
        }
    }
}

/// @brief 高さ場の面の候補を集める。鉛直方向の高さ場は交点が 1 個なので定数時間の格子照会、回転した高さ場は全セルを調べる。
void CollectHeightfieldHits(const SurfaceQuery& query, SurfaceBest& best)
{
    const auto& terrain = query.terrain;
    const auto& reference = query.reference;
    const auto localUp = query.transform.worldRotation.Inverse() * math::Vector3::UP;
    if (query.selection == SurfaceSelection::TOP || (localUp.x == 0 && localUp.z == 0)) {
        TerrainSurfaceSample heightfield;
        if (TrySampleHeightfieldWorld(terrain, query.transform, reference.x, reference.z, heightfield, query.overrides)) {
            best.Accept(heightfield);
        }
    } else if (terrain.columns >= 2 && terrain.rows >= 2 && std::isfinite(terrain.cellSize) && terrain.cellSize > 0
        && std::isfinite(terrain.maxHeight) && terrain.heightData.size() == terrain.VertexCount()
        && (terrain.holeData.empty() || terrain.holeData.size() == terrain.CellCount())) {
        CollectRotatedHeightfieldHits(query, best);
    }
}

/// @brief 準備済みの投影で、ブロックごとに範囲外を除いてカスタム面の三角形を調べる。
void CollectPreparedSurfaceHits(const SurfaceQuery& query, const PreparedSurfaceEntry& prepared, SurfaceBest& best)
{
    const auto& terrain = query.terrain;
    const auto& reference = query.reference;
    const size_t triangleCount = terrain.surfaceIndices.size() / 3;
    for (size_t first = 0; first < triangleCount; first += SURFACE_PROJECTION_BLOCK_SIZE) {
        if (prepared.projectionBlocks[first / SURFACE_PROJECTION_BLOCK_SIZE].Rejects(reference.x, reference.z)) {
            continue;
        }
        const size_t last = (std::min)(first + SURFACE_PROJECTION_BLOCK_SIZE, triangleCount);
        for (size_t triangle = first; triangle < last; ++triangle) {
            const size_t i = triangle * 3;
            const SurfaceTriangle local{terrain.surfacePositions[terrain.surfaceIndices[i]],
                terrain.surfacePositions[terrain.surfaceIndices[i + 1]], terrain.surfacePositions[terrain.surfaceIndices[i + 2]]};
            TerrainSurfaceSample sample;
            if (VerticalProjectedTriangle(query.transform, local, prepared.projections[triangle], query.Line(), sample)) {
                best.Accept(sample);
            }
        }
    }
}

/// @brief 準備できないカスタム面を、三角形ごとに調べる。スクラッチが借りられれば頂点の変換を共有する。
void CollectFallbackSurfaceHits(const SurfaceQuery& query, SurfaceBest& best)
{
    const auto& terrain = query.terrain;
    if (terrain.surfaceIndices.empty()) {
        return;
    }
    SurfaceVertexScratchLease lease(terrain.surfacePositions.size());
    auto* scratch = lease.Get();
    const auto worldPoint = [&](uint32_t index) -> const math::Vector3& {
        if (!scratch->transformed[index]) {
            scratch->worldPositions[index] = SurfaceWorldPoint(query.transform, terrain.surfacePositions[index]);
            scratch->transformed[index] = true;
        }
        return scratch->worldPositions[index];
    };
    for (size_t i = 0; i < terrain.surfaceIndices.size(); i += 3) {
        const auto ia = terrain.surfaceIndices[i], ib = terrain.surfaceIndices[i + 1], ic = terrain.surfaceIndices[i + 2];
        const SurfaceTriangle local{terrain.surfacePositions[ia], terrain.surfacePositions[ib], terrain.surfacePositions[ic]};
        TerrainSurfaceSample sample;
        bool hit;
        if (scratch) {
            const auto& wa = worldPoint(ia);
            const auto& wb = worldPoint(ib);
            const auto& wc = worldPoint(ic);
            hit = VerticalProjectedTriangle(query.transform, local, PrepareProjection(wa, wb, wc), query.Line(), sample);
        } else {
            hit = VerticalTriangle(query.transform, local, query.Line(), sample);
        }
        if (hit) {
            best.Accept(sample);
        }
    }
}

/// @brief カスタムの面 (surfacePositions / surfaceIndices) の候補を集める。
/// @note 高さ場のコールバックの後に形状と姿勢の全ビットを照合し直す。貸出はコールバックをまたがない。
/// @return 形状が不正なら false。
bool CollectCustomSurfaceHits(const SurfaceQuery& query, SurfaceBest& best)
{
    const auto& terrain = query.terrain;
    PreparedSurfaceLease preparedLease(CanPrepareSurface(terrain));
    auto* prepared = preparedLease.Get();
    const auto preparation = prepared ? PrepareSurface(*prepared, terrain, query.transform)
        : (IsValidTerrainSurfaceGeometry(terrain.surfacePositions, terrain.surfaceIndices)
            ? SurfacePreparation::FALLBACK : SurfacePreparation::INVALID);
    if (preparation == SurfacePreparation::INVALID) {
        return false;
    }
    if (preparation == SurfacePreparation::PREPARED) {
        CollectPreparedSurfaceHits(query, *prepared, best);
    } else {
        CollectFallbackSurfaceHits(query, best);
    }
    return true;
}

bool SampleSurface(const SurfaceQuery& query, TerrainSurfaceSample& out)
{
    FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::SampleSurface");
    const auto& terrain = query.terrain;
    const auto& transform = query.transform;
    math::Vector3 normal;
    if (!terrain.enabled || !math::IsFinite(query.reference) || !std::isfinite(query.maxDistance) || query.maxDistance < 0
        || !math::IsFinite(transform.worldPosition) || !TryTerrainNormalToWorld(transform, math::Vector3::UP, normal)) {
        return false;
    }
    {
        FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::GeometryValidation");
        if (!ValidateSurfaceGeometryCached(terrain)) {
            return false;
        }
    }
    SurfaceBest best{query};
    {
        FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::Heightfield");
        CollectHeightfieldHits(query, best);
    }
    {
        FBZZ_PROFILE_SCOPE("TerrainSurfaceQuery::CustomSurface");
        if (!CollectCustomSurfaceHits(query, best)) {
            return false;
        }
    }
    if (!best.found) {
        return false;
    }
    out = best.best;
    return true;
}
}

bool TrySampleTerrainWorld(const TerrainComponent& terrain, const Transform& transform,
    float worldX, float worldZ, TerrainSurfaceSample& out)
{
    const math::Vector3 reference{worldX, 0, worldZ};
    return SampleSurface({terrain, transform, reference, 0, SurfaceSelection::TOP, {}}, out);
}
bool TrySampleTerrainWorld(const TerrainComponent& terrain, const Transform& transform,
    float worldX, float worldZ, TerrainSurfaceSample& out, std::span<const TerrainHeightOverride> overrides)
{
    const math::Vector3 reference{worldX, 0, worldZ};
    return SampleSurface({terrain, transform, reference, 0, SurfaceSelection::TOP, overrides}, out);
}
bool TrySampleTerrainFloorWorld(const TerrainComponent& terrain, const Transform& transform,
    const math::Vector3& reference, float maxDistance, TerrainSurfaceSample& out)
{
    return SampleSurface({terrain, transform, reference, maxDistance, SurfaceSelection::FLOOR, {}}, out);
}
bool TrySampleTerrainCeilingWorld(const TerrainComponent& terrain, const Transform& transform,
    const math::Vector3& reference, float maxDistance, TerrainSurfaceSample& out)
{
    return SampleSurface({terrain, transform, reference, maxDistance, SurfaceSelection::CEILING, {}}, out);
}
}
