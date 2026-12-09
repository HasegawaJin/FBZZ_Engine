/// @file    TerrainScatter.cpp
/// @brief   標高・傾斜・層で絞った配置を決定的な格子から一括生成する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include "TerrainScatter.hpp"
#include "TerrainAuthoring.hpp"
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Terrain/TerrainSurfaceQuery.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/World/WorldCell.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::editor {
namespace terrain_scatter_detail {
constexpr uint32_t MAX_CANDIDATES = 1000000;

bool ValidTransform(const scene::Transform& transform)
{
    const auto scale = transform.worldScale;
    const float length = transform.worldRotation.Length();
    return math::IsFinite(transform.worldPosition) && math::IsFinite(scale)
        && std::abs(scale.x) >= 0.00001f && std::abs(scale.y) >= 0.00001f && std::abs(scale.z) >= 0.00001f
        && std::isfinite(length) && std::abs(length - 1.0f) <= 0.001f;
}

uint32_t Mix(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    return value ^ (value >> 16);
}

bool ApplyPlacementCellBudget(std::vector<renderer::InstancePlacement>& staged, const math::Matrix4& targetWorld,
    uint32_t cap, uint32_t seed, TerrainPaintDiagnostics* diagnostics)
{
    struct RankedPlacement {
        scene::WorldCellId cell; ///< 配置を含むワールドセル。
        uint64_t rank; ///< 配置の優先順位を決める値。小さいほど先に採用する。
        size_t slot; ///< 配置の候補の番号。
    };
    const scene::WorldCellGrid grid{{}, scene::VEGETATION_BUDGET_CELL_SIZE};
    std::vector<RankedPlacement> ranked;
    ranked.reserve(staged.size());
    for (size_t slot = 0; slot < staged.size(); ++slot) {
        const auto& placement = staged[slot];
        const auto world = targetWorld * math::Vector4{placement.position, 1.0f};
        scene::WorldCellId cell;
        if (!scene::TryLocateWorldCell(grid, {world.x, world.y, world.z}, cell)) {
            return false;
        }
        ranked.push_back({cell, scene::WorldCellSeed(seed, cell, placement.id), slot});
    }
    std::sort(ranked.begin(), ranked.end(), [](const RankedPlacement& left, const RankedPlacement& right) {
        if (left.cell != right.cell) {
            return left.cell < right.cell;
        }
        if (left.rank != right.rank) {
            return left.rank < right.rank;
        }
        return left.slot < right.slot;
    });
    std::vector<uint8_t> kept(staged.size());
    uint32_t cellCount = 0;
    for (size_t index = 0; index < ranked.size(); ++index) {
        if (index == 0 || ranked[index - 1].cell != ranked[index].cell) {
            cellCount = 0;
        }
        const auto slot = ranked[index].slot;
        if (cellCount++ < cap) {
            kept[slot] = 1;
        } else if (diagnostics) {
            auto& rejected = diagnostics->counts[static_cast<size_t>(TerrainPaintReason::CELL_BUDGET)];
            if (++rejected <= 64) {
                const auto point = targetWorld * math::Vector4{staged[slot].position, 1.0f};
                diagnostics->points.push_back({{point.x, point.y, point.z}, TerrainPaintReason::CELL_BUDGET});
            }
        }
    }
    size_t output = 0;
    for (size_t slot = 0; slot < staged.size(); ++slot) {
        if (kept[slot]) {
            staged[output++] = staged[slot];
        }
    }
    if (diagnostics) {
        diagnostics->counts[static_cast<size_t>(TerrainPaintReason::ACCEPTED)] -= staged.size() - output;
    }
    staged.resize(output);
    return true;
}

float UnitRandom(uint32_t key, uint32_t channel)
{
    return static_cast<float>(Mix(key ^ (channel * 0x9e3779b9u)) >> 8) / 16777216.0f;
}

math::Quaternion PlacementRotation(const TerrainScatterSettings& settings, const math::Vector3& normal, float sample)
{
    if (settings.alignDownslope) {
        const auto downhill = normal * normal.y - math::Vector3::UP;
        // ほぼ平坦な場所では勾配の方向が安定しないため、通常の yaw に戻す。
        if (downhill.LengthSq() > 0.000001f) {
            const float yaw = math::ToRad(std::lerp(-settings.downslopeJitter, settings.downslopeJitter, sample));
            return math::Quaternion::LookRotation(downhill.Normalized(), normal)
                * math::Quaternion::FromAxisAngle(math::Vector3::UP, yaw);
        }
    }
    const float yaw = math::ToRad(std::lerp(settings.minYaw, settings.maxYaw, sample));
    const auto rotation = math::Quaternion::FromAxisAngle(math::Vector3::UP, yaw);
    if (!settings.alignToNormal && !settings.alignDownslope) {
        return rotation;
    }
    const auto axis = math::Vector3::Cross(math::Vector3::UP, normal);
    return math::Quaternion{axis.x, axis.y, axis.z, 1.0f + normal.y}.Normalized() * rotation;
}

/// @note Quaternion::FromEuler と同じ YXZ 順。特異点では Z=0 として同じ姿勢を表す。
math::Vector3 EulerRadians(const math::Quaternion& rotation)
{
    const auto matrix = math::Matrix4::Rotate(rotation);
    const float pitch = std::asin(std::clamp(-matrix.m[1][2], -1.0f, 1.0f));
    if (std::abs(std::cos(pitch)) <= 0.000001f) {
        return {pitch, std::atan2(-matrix.m[2][0], matrix.m[0][0]), 0.0f};
    }
    return {pitch, std::atan2(matrix.m[0][2], matrix.m[2][2]), std::atan2(matrix.m[1][0], matrix.m[1][1])};
}

} // namespace terrain_scatter_detail

float SampleTerrainLayerWeight(const scene::TerrainComponent& terrain, float x, float z, int layer)
{
    const float gx = x / terrain.cellSize, gz = z / terrain.cellSize;
    const int ix = std::clamp(static_cast<int>(gx), 0, terrain.columns - 2);
    const int iz = std::clamp(static_cast<int>(gz), 0, terrain.rows - 2);
    const float fx = std::clamp(gx - static_cast<float>(ix), 0.0f, 1.0f);
    const float fz = std::clamp(gz - static_cast<float>(iz), 0.0f, 1.0f);
    return std::lerp(std::lerp(terrain.GetLayerWeightAtGrid(ix, iz, layer), terrain.GetLayerWeightAtGrid(ix + 1, iz, layer), fx),
        std::lerp(terrain.GetLayerWeightAtGrid(ix, iz + 1, layer), terrain.GetLayerWeightAtGrid(ix + 1, iz + 1, layer), fx), fz);
}

namespace terrain_scatter_detail {

/// @note ブラシの距離は高さ差を含めず、地形軸に沿った world m で測る。
struct ScatterPlane {
    const scene::Transform& transform; ///< 地形のトランスフォーム。参照先は呼び出し側が保持する。
    math::Quaternion inverseRotation; ///< ワールドから地形ローカルへの逆回転。

    math::Vector3 Project(const math::Vector3& world) const
    {
        const auto point = inverseRotation * (world - transform.worldPosition);
        return {point.x * std::copysign(1.0f, transform.worldScale.x), 0.0f,
            point.z * std::copysign(1.0f, transform.worldScale.z)};
    }
};

template<typename CenterAt>
float PolygonCoverageEdge(const math::Vector3& point, size_t count, CenterAt centerAt)
{
    if (count < 3) {
        return -INFINITY;
    }
    bool inside = false;
    float nearest = INFINITY;
    for (size_t i = 0, j = count - 1; i < count; j = i++) {
        const auto a = centerAt(j), b = centerAt(i), delta = b - a;
        const float lengthSq = delta.LengthSq();
        const float t = lengthSq > 0 ? std::clamp(math::Vector3::Dot(point - a, delta) / lengthSq, 0.0f, 1.0f) : 0;
        nearest = std::min(nearest, (point - (a + delta * t)).Length());
        if ((a.z > point.z) != (b.z > point.z) && point.x < (b.x - a.x) * (point.z - a.z) / (b.z - a.z) + a.x) {
            inside = !inside;
        }
    }
    return !inside && nearest > 0.0001f ? -INFINITY : nearest;
}

float CoverageFromEdge(const TerrainScatterBrush& brush, float edge)
{
    if (edge < 0) {
        return 0;
    }
    return brush.feather > 0 ? std::clamp(edge / (brush.radius * brush.feather), 0.0f, 1.0f) : 1.0f;
}

math::Vector3 ProjectCoveragePoint(const math::Quaternion& inverse, const math::Vector3& origin,
    const math::Vector3& world)
{
    auto point = inverse * (world - origin);
    point.y = 0;
    return point;
}

/// @note 1 回のダブに要るのは近くの中心だけ。多角形の被覆は、元の順序つきの辺の走査を保つ。
class TerrainScatterCoverage {
public:
    TerrainScatterCoverage(const scene::Transform& terrain, const TerrainScatterBrush& brush)
        : m_origin(terrain.worldPosition), m_inverse(terrain.worldRotation.Inverse()), m_brush(brush)
    {
        m_centers.reserve(brush.centers.size());
        for (const auto& center : brush.centers) {
            m_centers.push_back(Project(center));
        }
        if (brush.polygon || m_centers.size() <= 16) {
            return;
        }
        m_cells.reserve(m_centers.size());
        for (const auto& center : m_centers) {
            Cell cell;
            if (!Locate(center, cell)) {
                m_cells.clear();
                return;
            }
            m_cellMin = {(std::min)(m_cellMin.x, cell.x), (std::min)(m_cellMin.z, cell.z)};
            m_cellMax = {(std::max)(m_cellMax.x, cell.x), (std::max)(m_cellMax.z, cell.z)};
            m_cells[cell].push_back(center);
        }
    }

    /// @brief ワールド座標の点が、ブラシの領域にどれだけ覆われるかを求める。
    /// @param[in] world 調べるワールド座標 [m]。
    /// @return 被覆率 [0,1]。領域の外は 0。
    [[nodiscard]] float At(const math::Vector3& world) const
    {
        const auto point = Project(world);
        float edge = -INFINITY;
        if (m_brush.polygon) {
            edge = PolygonCoverageEdge(point, m_centers.size(), [&](size_t index) { return m_centers[index]; });
        } else {
            const auto accumulate = [&](const auto& centers) {
                for (const auto& center : centers) {
                    edge = std::max(edge, m_brush.radius - (point - center).Length());
                }
            };
            Cell cell;
            if (m_cells.empty() || !Locate(point, cell)) {
                accumulate(m_centers);
            } else {
                if (cell.x < m_cellMin.x - 1 || cell.x > m_cellMax.x + 1
                    || cell.z < m_cellMin.z - 1 || cell.z > m_cellMax.z + 1) {
                    return 0;
                }
                for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
                    const auto found = m_cells.find({cell.x + dx, cell.z + dz});
                    if (found != m_cells.end()) {
                        accumulate(found->second);
                    }
                }
            }
        }
        return CoverageFromEdge(m_brush, edge);
    }

private:
    struct Cell {
        int32_t x = 0, z = 0; ///< 格子セルの X 番号と Z 番号。
        bool operator==(const Cell&) const = default; ///< セルの等値比較。
    };
    struct CellHash {
        size_t operator()(Cell cell) const
        {
            return Mix(static_cast<uint32_t>(cell.x)) ^ (static_cast<size_t>(Mix(static_cast<uint32_t>(cell.z))) << 1);
        }
    };

    /// @brief ワールド座標を地形ローカル座標へ変換する。
    /// @param[in] world 変換するワールド座標 [m]。
    /// @return 地形ローカル座標 [m]。
    [[nodiscard]] math::Vector3 Project(const math::Vector3& world) const
    {
        return ProjectCoveragePoint(m_inverse, m_origin, world);
    }

    /// @brief 点が属する格子セルを求める。
    /// @param[in] point 地形ローカル座標 [m]。
    /// @param[out] out セルの番号。
    /// @return 座標が範囲外 (非有限または大きすぎる) なら false。
    [[nodiscard]] bool Locate(const math::Vector3& point, Cell& out) const
    {
        // 元の float の距離判定の丸めを覆うため、セルは半径より広くとる。
        const double cellSize = 2.0 * m_brush.radius;
        const double x = static_cast<double>(point.x) / cellSize;
        const double z = static_cast<double>(point.z) / cellSize;
        constexpr double LIMIT = 1.0e9;
        if (!(std::abs(x) < LIMIT && std::abs(z) < LIMIT)) {
            return false;
        }
        out = {static_cast<int32_t>(std::floor(x)), static_cast<int32_t>(std::floor(z))};
        return true;
    }

    math::Vector3 m_origin; ///< 地形ローカルでの原点。
    math::Quaternion m_inverse; ///< ワールドから地形ローカルへの逆回転。
    TerrainScatterBrush m_brush; ///< ブラシの設定。
    std::vector<math::Vector3> m_centers; ///< ブラシの中心。地形ローカル座標。
    std::unordered_map<Cell, std::vector<math::Vector3>, CellHash> m_cells; ///< 格子セルごとの中心の一覧。
    Cell m_cellMin{INT32_MAX, INT32_MAX}, m_cellMax{INT32_MIN, INT32_MIN}; ///< 中心が含まれるセル範囲の最小値と最大値。
};
} // namespace terrain_scatter_detail

const char* TerrainPaintReasonLabel(TerrainPaintReason reason)
{
    constexpr const char* labels[]{"Accepted", "Density / edge fade", "Terrain hole", "Height", "Slope", "Ground layer",
        "Water clearance", "Path clearance", "Existing object", "Minimum spacing", "Occupied cell", "Vegetation cell budget"};
    const auto i = static_cast<size_t>(reason);
    return i < std::size(labels) ? labels[i] : "Unknown";
}

float TerrainRegionCoverage(const scene::Transform& terrain, const TerrainScatterBrush& brush, const math::Vector3& world)
{
    using namespace terrain_scatter_detail;
    const auto inverse = terrain.worldRotation.Inverse();
    const auto project = [&](const auto& value) { return ProjectCoveragePoint(inverse, terrain.worldPosition, value); };
    const auto point = project(world);
    if (brush.polygon) {
        return CoverageFromEdge(brush, PolygonCoverageEdge(point, brush.centers.size(), [&](size_t i) { return project(brush.centers[i]); }));
    }
    float edge = -INFINITY;
    for (const auto& center : brush.centers) {
        edge = std::max(edge, brush.radius - (point - project(center)).Length());
    }
    return CoverageFromEdge(brush, edge);
}

bool ValidateTerrainRegion(const scene::Transform& terrain, const TerrainScatterBrush& brush)
{
    using namespace terrain_scatter_detail;
    // 丸ブラシと多角形で共通の点数上限と減衰設定を確認する。
    if (brush.centers.empty() || brush.centers.size() > TERRAIN_SCATTER_STROKE_LIMIT) {
        return false;
    }
    if (!std::isfinite(brush.radius) || brush.radius < 0.25f || brush.radius > TERRAIN_PAINT_MAX_BRUSH_RADIUS) {
        return false;
    }
    if (!std::isfinite(brush.feather) || brush.feather < 0 || brush.feather > 1) {
        return false;
    }
    for (const auto& center : brush.centers) {
        if (!math::IsFinite(center)) {
            return false;
        }
    }
    if (!brush.polygon) {
        return true;
    }
    if (brush.centers.size() < 3) {
        return false;
    }
    const auto inverse = terrain.worldRotation.Inverse();
    std::vector<math::Vector3> points;
    points.reserve(brush.centers.size());
    for (const auto& p : brush.centers) {
        const auto point = inverse * (p - terrain.worldPosition);
        if (!math::IsFinite(point)) {
            return false;
        }
        points.push_back(point);
    }
    const auto cross = [](const auto& a, const auto& b, const auto& c) { return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x); };
    struct Edge {
        size_t index; ///< 辺の始点の番号。
        float minX, maxX, minZ, maxZ; ///< 辺の X 範囲と Z 範囲。
    };
    std::vector<Edge> edges;
    edges.reserve(points.size());
    double area = 0;
    const size_t n = points.size();
    for (size_t i = 0; i < n; ++i) {
        const auto& a = points[i];
        const auto& b = points[(i + 1) % n];
        if ((a - b).LengthSq() < 0.000001f) {
            return false;
        }
        area += static_cast<double>(a.x) * b.z - static_cast<double>(a.z) * b.x;
        edges.push_back({i, (std::min)(a.x, b.x), (std::max)(a.x, b.x), (std::min)(a.z, b.z), (std::max)(a.z, b.z)});
    }
    if (!std::isfinite(area) || std::abs(area) <= 0.0001) {
        return false;
    }
    std::sort(edges.begin(), edges.end(), [](const Edge& left, const Edge& right) { return left.minX < right.minX; });
    // 左端で並べると、重ならない X 区間の判定を省ける。接する区間には、まだ交差の判定が要る。
    for (size_t i = 0; i < n; ++i) {
        const auto& left = edges[i];
        const auto& a = points[left.index];
        const auto& b = points[(left.index + 1) % n];
        for (size_t j = i + 1; j < n && edges[j].minX <= left.maxX; ++j) {
            const auto& right = edges[j];
            if (left.minZ > right.maxZ || right.minZ > left.maxZ
                || (left.index + 1) % n == right.index || (right.index + 1) % n == left.index) {
                continue;
            }
            const auto& c = points[right.index];
            const auto& d = points[(right.index + 1) % n];
            const float first = cross(a,b,c) * cross(a,b,d);
            const float second = cross(c,d,a) * cross(c,d,b);
            if (first <= 0 && second <= 0) {
                return false;
            }
        }
    }
    return true;
}

bool BuildTerrainScatter(const scene::TerrainComponent& terrain,
    const scene::Transform& terrainTransform, const scene::Transform& targetTransform,
    const TerrainScatterSettings& settings, std::vector<renderer::InstancePlacement>& placements,
    std::string& reason, const TerrainScatterBrush* brush,
    const std::function<bool(const math::Vector3&)>& accepts, TerrainPaintDiagnostics* diagnostics,
    const std::function<TerrainPaintReason(const math::Vector3&)>& classify, const TerrainMapRaster* densityMap)
{
    using namespace terrain_scatter_detail;
    const auto fail = [&](const char* text) {
        reason = text;
        return false;
    };

    // 範囲を検査する前に、全項目の非有限値を同じ診断で報告する。
    const float finiteValues[] = {settings.spacing, settings.density, settings.minHeight, settings.maxHeight,
        settings.minSlope, settings.maxSlope, settings.layerThreshold, settings.minScale, settings.maxScale,
        settings.minYaw, settings.maxYaw, settings.downslopeJitter, settings.embedDepth, settings.minimumDistance};
    for (float value : finiteValues) {
        if (!std::isfinite(value)) {
            return fail("Specify finite numbers for the placement conditions.");
        }
    }

    constexpr char INVALID_RANGE[] = "The placement condition range or its limits are invalid.";
    const bool invalidSampling = settings.spacing < 0.25f || settings.spacing > 10000.0f
        || settings.density < 0.0f || settings.density > 1.0f;
    if (invalidSampling) {
        return fail(INVALID_RANGE);
    }
    const bool invalidSurfaceFilter = settings.minHeight > settings.maxHeight
        || settings.minSlope < 0.0f || settings.maxSlope > 90.0f || settings.minSlope > settings.maxSlope
        || settings.layer < -1 || settings.layer >= terrain.LayerCount()
        || settings.layerThreshold < 0.0f || settings.layerThreshold > 1.0f;
    if (invalidSurfaceFilter) {
        return fail(INVALID_RANGE);
    }
    const bool invalidPlacement = settings.minScale < 0.01f || settings.maxScale > 100.0f
        || settings.minScale > settings.maxScale || settings.minYaw < -360.0f
        || settings.maxYaw > 360.0f || settings.minYaw > settings.maxYaw
        || settings.downslopeJitter < 0.0f || settings.downslopeJitter > 180.0f
        || settings.embedDepth < 0.0f || settings.embedDepth > 100.0f;
    if (invalidPlacement) {
        return fail(INVALID_RANGE);
    }
    const bool invalidSpacingOrBudget = settings.minimumDistance < 0.0f || settings.minimumDistance > 10000.0f
        || settings.maxInstances == 0 || settings.maxInstances > MAX_CANDIDATES
        || settings.maxPlacementsPerCell > MAX_CANDIDATES;
    if (invalidSpacingOrBudget) {
        return fail(INVALID_RANGE);
    }

    // 配置先のスケールと地形データを確認する。消去ブラシでは新しい配置や層の検索を行わない。
    if (brush && settings.maxPlacementsPerCell != 0) {
        return fail("Specify the 128 m cell placement budget for whole-terrain scatter.");
    }
    if (!ValidTransform(terrainTransform) || !ValidTransform(targetTransform)) {
        return fail("The Transform of the terrain or placement target is non-finite or non-invertible.");
    }
    const auto targetScale = targetTransform.worldScale;
    const bool addsPlacements = !brush || !brush->erase;
    if (addsPlacements) {
        const bool invalidScale = targetScale.x <= 0.0f
            || std::abs(targetScale.y - targetScale.x) > targetScale.x * 0.00001f
            || std::abs(targetScale.z - targetScale.x) > targetScale.x * 0.00001f
            || settings.minScale / targetScale.x < 0.00001f;
        if (invalidScale) {
            return fail("The world scale of the placement target must be a positive uniform scale.");
        }
    }

    constexpr char INVALID_TERRAIN[] = "The terrain height, hole or layer data is invalid.";
    const bool invalidDimensions = terrain.columns < 2 || terrain.rows < 2
        || terrain.columns > 4097 || terrain.rows > 4097;
    if (invalidDimensions || terrain.heightData.size() != terrain.VertexCount()) {
        return fail(INVALID_TERRAIN);
    }
    const bool invalidHeightScale = !std::isfinite(terrain.cellSize) || terrain.cellSize <= 0.0f
        || !std::isfinite(terrain.maxHeight);
    if (invalidHeightScale) {
        return fail(INVALID_TERRAIN);
    }
    if (!terrain.holeData.empty() && terrain.holeData.size() != terrain.CellCount()) {
        return fail(INVALID_TERRAIN);
    }
    if (addsPlacements && settings.layer >= 0 && !terrain.HasValidSplat()) {
        return fail(INVALID_TERRAIN);
    }
    if (!brush) {
        for (float value : terrain.heightData) {
            if (!std::isfinite(value) || !std::isfinite(value * terrain.maxHeight)) {
                return fail("The terrain height contains a non-finite value.");
            }
        }
    }

    // ブラシの範囲を地形平面へ写し、消去ならここで既存配置を間引く。
    const ScatterPlane plane{terrainTransform, terrainTransform.worldRotation.Inverse()};
    std::vector<math::Vector3> centers;
    std::optional<TerrainScatterCoverage> brushCoverage;
    if (brush) {
        if (!ValidateTerrainRegion(terrainTransform, *brush)) {
            return fail("Specify the brush with 1 to 512 points and a radius of 0.25 to 1024 m.");
        }
        centers.reserve(brush->centers.size());
        for (const auto& point : brush->centers) {
            const auto center = plane.Project(point);
            if (!math::IsFinite(point) || !math::IsFinite(center)) {
                return fail("The brush coordinates are invalid.");
            }
            centers.push_back(center);
        }
        brushCoverage.emplace(terrainTransform, *brush);
        if (brush->erase) {
            const auto world = targetTransform.GetWorldMatrix();
            std::erase_if(placements, [&](const renderer::InstancePlacement& placement) {
                const auto point = world * math::Vector4{placement.position.x, placement.position.y, placement.position.z, 1.0f};
                return brushCoverage->At({point.x, point.y, point.z}) > 0.0f;
            });
            reason.clear();
            return true;
        }
    }
    // ワールド間隔から格子の寸法を求め、添字や座標に変換できる範囲か確認する。
    const double width = static_cast<double>(terrain.columns - 1) * terrain.cellSize;
    const double depth = static_cast<double>(terrain.rows - 1) * terrain.cellSize;
    const double stepX = settings.spacing / std::abs(static_cast<double>(terrainTransform.worldScale.x));
    const double stepZ = settings.spacing / std::abs(static_cast<double>(terrainTransform.worldScale.z));
    const double columns = std::ceil(width / stepX);
    const double rows = std::ceil(depth / stepZ);
    constexpr char INVALID_GRID[] = "There would be more than 1 million placement candidates. Increase the spacing.";
    const bool invalidGridDimensions = !std::isfinite(columns) || !std::isfinite(rows)
        || columns < 1.0 || rows < 1.0
        || columns > std::numeric_limits<uint32_t>::max() || rows > std::numeric_limits<uint32_t>::max();
    if (invalidGridDimensions) {
        return fail(INVALID_GRID);
    }
    if (!brush && columns * rows > MAX_CANDIDATES) {
        return fail(INVALID_GRID);
    }
    if (width > std::numeric_limits<float>::max() || depth > std::numeric_limits<float>::max()) {
        return fail(INVALID_GRID);
    }
    const uint32_t nx = static_cast<uint32_t>(columns), nz = static_cast<uint32_t>(rows);
    const auto worldMatrix = terrainTransform.GetWorldMatrix();
    const auto targetInverseRotation = targetTransform.worldRotation.Inverse();
    std::vector<renderer::InstancePlacement> staged;
    std::unordered_set<uint64_t> occupied;
    std::unordered_set<uint32_t> usedIds;
    uint32_t nextId = 1;
    // 地形平面上の近傍だけを調べ、大量の既存配置でも全件対比較を避ける。
    std::map<std::pair<int64_t, int64_t>, std::vector<math::Vector3>> neighbors;
    const auto neighborhood = [&](const math::Vector3& position) {
        const auto p = plane.Project(position);
        const double distance = std::max(settings.minimumDistance, 0.001f);
        return std::pair<int64_t, int64_t>{static_cast<int64_t>(std::clamp(std::floor(p.x / distance), -1.0e12, 1.0e12)),
            static_cast<int64_t>(std::clamp(std::floor(p.z / distance), -1.0e12, 1.0e12))};
    };
    const auto remember = [&](const math::Vector3& position) {
        if (settings.minimumDistance > 0.0f) {
            neighbors[neighborhood(position)].push_back(plane.Project(position));
        }
    };
    const auto cellAt = [&](const math::Vector3& world) -> uint64_t {
        const auto p = plane.Project(world);
        const double x = std::floor(static_cast<double>(p.x) / settings.spacing);
        const double z = std::floor(static_cast<double>(p.z) / settings.spacing);
        return x >= 0.0 && x < columns && z >= 0.0 && z < rows
            ? static_cast<uint64_t>(z) * nx + static_cast<uint64_t>(x) + 1 : 0;
    };
    if (brush) {
        const auto targetWorld = targetTransform.GetWorldMatrix();
        staged = placements;
        for (const auto& placement : staged) {
            const auto point = targetWorld * math::Vector4{placement.position.x, placement.position.y, placement.position.z, 1.0f};
            const auto cell = cellAt({point.x, point.y, point.z});
            if (cell != 0) {
                occupied.insert(cell);
            }
            if (placement.active) {
                remember({point.x, point.y, point.z});
            }
            usedIds.insert(placement.id);
        }
    } else {
        staged.reserve(std::min(nx * nz, settings.maxInstances));
    }
    const auto sample = [&](uint32_t x, uint32_t z) {
        const uint64_t id = static_cast<uint64_t>(z) * nx + x + 1;
        const uint32_t key = Mix(static_cast<uint32_t>(id) ^ static_cast<uint32_t>(id >> 32)) ^ Mix(settings.seed);
        const double startX = x * stepX, startZ = z * stepZ;
        const float localX = static_cast<float>(startX + std::min(stepX, width - startX) * (0.15 + 0.7 * UnitRandom(key, 1)));
        const float localZ = static_cast<float>(startZ + std::min(stepZ, depth - startZ) * (0.15 + 0.7 * UnitRandom(key, 2)));
        return math::Vector3{localX, 0.0f, localZ};
    };
    const auto place = [&](uint32_t x, uint32_t z) {
            const uint64_t id = static_cast<uint64_t>(z) * nx + x + 1;
            const uint32_t key = Mix(static_cast<uint32_t>(id) ^ static_cast<uint32_t>(id >> 32)) ^ Mix(settings.seed);
            const auto local = sample(x, z);
            const float localX = local.x, localZ = local.z;
            const float height = terrain.GetHeightAt(localX, localZ);
            const auto point = worldMatrix * math::Vector4{localX, height, localZ, 1.0f};
            const math::Vector3 worldPosition{point.x, point.y, point.z};
            const auto record = [&](TerrainPaintReason value) {
                if (diagnostics) {
                    ++diagnostics->counts[static_cast<size_t>(value)];
                    if (diagnostics->counts[static_cast<size_t>(value)] <= 64 && value != TerrainPaintReason::ACCEPTED) {
                        diagnostics->points.push_back({worldPosition, value});
                    }
                }
                return true;
            };
            if (terrain.IsHoleAtLocal(localX, localZ)) {
                return record(TerrainPaintReason::HOLE);
            }
            const float weight = settings.layer < 0 ? 1.0f : SampleTerrainLayerWeight(terrain, localX, localZ, settings.layer);
            if (weight <= 0.0f || weight < settings.layerThreshold) {
                return record(TerrainPaintReason::LAYER);
            }
            const float coverage = brushCoverage ? brushCoverage->At(worldPosition) : 1.0f;
            const float densityWeight = densityMap ? densityMap->Sample(static_cast<float>(localX / width),
                static_cast<float>(localZ / depth)) : 1.0f;
            if (UnitRandom(key, 3) >= settings.density * weight * coverage * densityWeight) {
                return record(TerrainPaintReason::DENSITY);
            }
            math::Vector3 worldNormal;
            if (!math::IsFinite(worldPosition) || !scene::TryTerrainNormalToWorld(terrainTransform, terrain.GetNormalAt(localX, localZ), worldNormal)) {
                return fail("The placement point position or normal cannot be represented with finite values.");
            }
            const float slope = math::ToDeg(std::acos(std::clamp(worldNormal.y, -1.0f, 1.0f)));
            if (worldPosition.y < settings.minHeight || worldPosition.y > settings.maxHeight) {
                return record(TerrainPaintReason::HEIGHT);
            }
            if (slope < settings.minSlope || slope > settings.maxSlope) {
                return record(TerrainPaintReason::SLOPE);
            }
            if (classify) {
                const auto rejected = classify(worldPosition);
                if (rejected != TerrainPaintReason::ACCEPTED) {
                    return record(rejected);
                }
            }
            if (accepts && !accepts(worldPosition)) {
                return record(TerrainPaintReason::OBSTACLE);
            }
            if (settings.minimumDistance > 0.0f) {
                const auto cell = neighborhood(worldPosition);
                const auto projected = plane.Project(worldPosition);
                for (int64_t dz = -1; dz <= 1; ++dz) for (int64_t dx = -1; dx <= 1; ++dx) {
                    const auto found = neighbors.find({cell.first + dx, cell.second + dz});
                    if (found != neighbors.end()) for (const auto& other : found->second)
                        if ((projected - other).LengthSq() < settings.minimumDistance * settings.minimumDistance) {
                            return record(TerrainPaintReason::SPACING);
                        }
                }
            }
            const auto embeddedPosition = worldPosition - worldNormal * settings.embedDepth;
            if (brush) {
                const auto cell = cellAt(embeddedPosition);
                if (occupied.contains(id) || (cell && !occupied.insert(cell).second)) {
                    return record(TerrainPaintReason::OCCUPIED);
                }
            }
            if (settings.maxPlacementsPerCell == 0 && staged.size() >= settings.maxInstances) {
                return fail("The placement count exceeds the limit. Lower the density or raise the limit.");
            }
            const auto rotation = PlacementRotation(settings, worldNormal, UnitRandom(key, 4));
            const float scale = std::lerp(settings.minScale, settings.maxScale, UnitRandom(key, 5)) / targetScale.x;
            uint32_t instanceId = static_cast<uint32_t>(id);
            if (brush && (id > static_cast<uint64_t>(std::numeric_limits<int>::max()) || !usedIds.insert(instanceId).second)) {
                while (!usedIds.insert(nextId).second) {
                    ++nextId;
                }
                instanceId = nextId++;
            }
            renderer::InstancePlacement placement{instanceId,
                (targetInverseRotation * (embeddedPosition - targetTransform.worldPosition)) / targetScale.x,
                EulerRadians((targetInverseRotation * rotation).Normalized()), {scale, scale, scale}, true};
            if (!math::IsFinite(placement.position) || !math::IsFinite(placement.eulerRadians) || !math::IsFinite(placement.scale)) {
                return fail("The local transform of the placement target cannot be represented with finite values.");
            }
            record(TerrainPaintReason::ACCEPTED);
            staged.push_back(placement);
            remember(worldPosition);
            return true;
    };
    if (brush && settings.density > 0.0f) {
        std::unordered_set<uint64_t> covered;
        uint64_t visits = 0;
        const auto bound = [&](double value, double limit) {
            return static_cast<uint64_t>(std::clamp(std::floor(value / settings.spacing), 0.0, limit - 1.0));
        };
        const float radiusSq = brush->radius * brush->radius;
        const float scaleX = std::abs(terrainTransform.worldScale.x), scaleZ = std::abs(terrainTransform.worldScale.z);
        if (brush->polygon) {
            math::Vector3 lo{INFINITY,0,INFINITY}, hi{-INFINITY,0,-INFINITY};
            for (const auto& c : centers) {
                lo.x=std::min(lo.x,c.x);
                lo.z=std::min(lo.z,c.z);
                hi.x=std::max(hi.x,c.x);
                hi.z=std::max(hi.z,c.z);
            }
            const auto x0=bound(lo.x,columns),x1=bound(hi.x,columns),z0=bound(lo.z,rows),z1=bound(hi.z,rows);
            if ((x1-x0+1)*(z1-z0+1)>MAX_CANDIDATES) {
                return fail("The range would have more than 1 million candidates. Split the range.");
            }
            for(uint64_t z=z0;z<=z1;++z) for(uint64_t x=x0;x<=x1;++x) {
                const auto p=sample(static_cast<uint32_t>(x),static_cast<uint32_t>(z));
                const auto w=worldMatrix*math::Vector4{p,1};
                if (brushCoverage->At({w.x,w.y,w.z}) > 0.0f) {
                    covered.insert(z*nx+x);
                }
            }
        }
        for (const auto& center : centers) {
            if (brush->polygon) {
                break;
            }
            if (center.x + brush->radius < 0.0f || center.z + brush->radius < 0.0f
                || center.x - brush->radius > width * scaleX || center.z - brush->radius > depth * scaleZ) {
                continue;
            }
            const auto x0 = bound(static_cast<double>(center.x) - brush->radius, columns);
            const auto x1 = bound(static_cast<double>(center.x) + brush->radius, columns);
            const auto z0 = bound(static_cast<double>(center.z) - brush->radius, rows);
            const auto z1 = bound(static_cast<double>(center.z) + brush->radius, rows);
            const auto columnCount = x1 - x0 + 1, rowCount = z1 - z0 + 1;
            if (columnCount > (MAX_CANDIDATES - visits) / rowCount) {
                return fail("The brush would have more than 1 million candidates. Reduce the radius or the stroke.");
            }
            visits += columnCount * rowCount;
            for (uint64_t z = z0; z <= z1; ++z) {
                for (uint64_t x = x0; x <= x1; ++x) {
                    const auto local = sample(static_cast<uint32_t>(x), static_cast<uint32_t>(z));
                    const math::Vector3 point{local.x * scaleX, 0.0f, local.z * scaleZ};
                    if ((point - center).LengthSq() <= radiusSq) {
                        covered.insert(z * nx + x);
                    }
                }
            }
        }
        std::vector<uint64_t> order(covered.begin(), covered.end());
        std::sort(order.begin(), order.end());
        for (uint64_t cell : order)
            if (!place(static_cast<uint32_t>(cell % nx), static_cast<uint32_t>(cell / nx))) {
                return false;
            }
    } else if (!brush) {
        for (uint32_t z = 0; z < nz && settings.density > 0.0f; ++z) {
            for (uint32_t x = 0; x < nx; ++x)
                if (!place(x, z)) {
                    return false;
                }
        }
    }
    if (settings.maxPlacementsPerCell != 0) {
        if (!ApplyPlacementCellBudget(staged, targetTransform.GetWorldMatrix(), settings.maxPlacementsPerCell,
            settings.seed, diagnostics)) {
            return fail("A placement point exceeds the coordinate range of the 128 m cell.");
        }
        if (staged.size() > settings.maxInstances) {
            return fail("The total placement limit is exceeded even after applying the cell budget.");
        }
    }
    placements = std::move(staged);
    reason.clear();
    return true;
}
} // namespace fbzz::editor
