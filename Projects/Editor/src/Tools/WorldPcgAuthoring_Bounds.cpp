/// @file    WorldPcgAuthoring_Bounds.cpp
/// @brief   World PCG の XZ 範囲の補助。配置・地形・水面の問い合わせ範囲と、地形編集で再計算が要る範囲を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace world_pcg_authoring {

bool InBounds(const scene::WorldCellBounds& bounds,const math::Vector3& point)
{
    return point.x >= bounds.min.x && point.x < bounds.max.x && point.z >= bounds.min.z && point.z < bounds.max.z;
}

bool IntersectsXZ(const scene::WorldCellBounds& a, const scene::WorldCellBounds& b)
{
    return a.min.x < b.max.x && a.max.x > b.min.x && a.min.z < b.max.z && a.max.z > b.min.z;
}

bool OverlapsQueryXZ(const scene::WorldCellBounds& bounds, const scene::WorldCellBounds& closed)
{
    return closed.max.x >= bounds.min.x && closed.min.x < bounds.max.x
        && closed.max.z >= bounds.min.z && closed.min.z < bounds.max.z;
}

bool ExactIdentityRotation(const math::Quaternion& rotation)
{
    return rotation.x == 0.0f && rotation.y == 0.0f && rotation.z == 0.0f && rotation.w == 1.0f;
}

bool ExactIdentityPose(const scene::Transform& pose)
{
    const auto& p = pose.worldPosition;
    const auto& s = pose.worldScale;
    return p.x == 0.0f && p.y == 0.0f && p.z == 0.0f
        && s.x == 1.0f && s.y == 1.0f && s.z == 1.0f && ExactIdentityRotation(pose.worldRotation);
}

/// @note 実際の不変の行を比べる。以前のパーティション格子で生成したアセットも含む。
std::optional<scene::WorldCellBounds> PlacementBounds(WorldPcgAuthoringState& state,
    const std::shared_ptr<const renderer::InstanceSetData>& snapshot)
{
    auto& cache = state.placementBounds;
    auto& cached = cache[snapshot.get()];
    if (cached.snapshot.lock() == snapshot && cached.revision == snapshot->revision) {
        return cached.bounds;
    }
    cached = {snapshot, snapshot->revision, {}};
    for (const auto& row : snapshot->placements) {
        if (!row.active) {
            continue;
        }
        const scene::WorldCellBounds point{row.position, row.position};
        if (cached.bounds) {
            auto& b = *cached.bounds;
            b.min.x = (std::min)(b.min.x, row.position.x);
            b.min.z = (std::min)(b.min.z, row.position.z);
            b.max.x = (std::max)(b.max.x, row.position.x);
            b.max.z = (std::max)(b.max.z, row.position.z);
        } else {
            cached.bounds = point;
        }
    }
    const auto result = cached.bounds;
    if (cache.size() > 4096) {
        std::erase_if(cache, [](const auto& item) { return item.second.snapshot.expired(); });
        if (cache.size() > 4096) {
            cache.clear();
        }
    }
    return result;
}

void IncludeXZ(scene::WorldCellBounds& bounds, const scene::WorldCellBounds& other)
{
    bounds.min.x = (std::min)(bounds.min.x, other.min.x);
    bounds.min.z = (std::min)(bounds.min.z, other.min.z);
    bounds.max.x = (std::max)(bounds.max.x, other.max.x);
    bounds.max.z = (std::max)(bounds.max.z, other.max.z);
}

std::optional<scene::WorldCellBounds> HeightfieldQueryBounds(const scene::TerrainComponent& terrain,
    const scene::Transform& world)
{
    if (terrain.columns < 2 || terrain.rows < 2 || !std::isfinite(terrain.cellSize)
        || terrain.cellSize <= 0.0f || world.worldScale.x == 0.0f || world.worldScale.z == 0.0f) {
        return {};
    }
    const auto axis = [](float origin, float scale, double length, float& min, float& max) {
        const double offset = length * scale;
        const double edge = origin + offset;
        // float の減算と除算の逆を取って範囲を広げる。ローカルの 0 と、タイルの継ぎ目ちょうどを含める。
        const double margin = 16.0 * std::numeric_limits<float>::epsilon()
            * (std::max)({1.0, std::abs(static_cast<double>(origin)), std::abs(offset), std::abs(edge)});
        const double lower = (std::min)(static_cast<double>(origin), edge) - margin;
        const double upper = (std::max)(static_cast<double>(origin), edge) + margin;
        constexpr double LIMIT = std::numeric_limits<float>::max();
        if (lower < -LIMIT || upper > LIMIT) {
            return false;
        }
        min = static_cast<float>(lower);
        max = static_cast<float>(upper);
        return true;
    };
    scene::WorldCellBounds bounds;
    if (!axis(world.worldPosition.x, world.worldScale.x,
            (terrain.columns - 1) * static_cast<double>(terrain.cellSize), bounds.min.x, bounds.max.x)
        || !axis(world.worldPosition.z, world.worldScale.z,
            (terrain.rows - 1) * static_cast<double>(terrain.cellSize), bounds.min.z, bounds.max.z)) {
        return {};
    }
    return bounds;
}

std::optional<scene::WorldCellBounds> SplineWaterQueryBounds(const scene::WaterComponent& water)
{
    if (scene::WaterSurfaceUsesHorizon(water) || !scene::UsesWaterSurfaceGeometry(water)) {
        return {};
    }
    const auto* geometry = scene::WaterSurfaceGeometry(water);
    if (!geometry) {
        return {};
    }
    // WaterSurfaceQuery.cpp の閉じた足跡の棄却に合わせる。変位の余白も含む。
    const float scale = (std::max)({std::abs(geometry->worldBoundsMin.x), std::abs(geometry->worldBoundsMax.x),
        std::abs(geometry->worldBoundsMin.z), std::abs(geometry->worldBoundsMax.z), 1.0f});
    const float tolerance = (std::max)(1.0e-5f, scale * 8.0f * std::numeric_limits<float>::epsilon());
    const float margin = water.SurfaceHeightBound();
    scene::WorldCellBounds bounds{{geometry->worldBoundsMin.x - margin - tolerance, 0.0f,
        geometry->worldBoundsMin.z - margin - tolerance}, {geometry->worldBoundsMax.x + margin + tolerance, 0.0f,
        geometry->worldBoundsMax.z + margin + tolerance}};
    if (!math::IsFinite(bounds.min) || !math::IsFinite(bounds.max) || bounds.min.x > bounds.max.x || bounds.min.z > bounds.max.z) {
        return {};
    }
    return bounds;
}

float HorizonWetHeightLimit(const scene::WaterComponent& water, const scene::Transform& world)
{
    constexpr float NO_LIMIT = std::numeric_limits<float>::infinity();
    if (!scene::WaterSurfaceUsesHorizon(water) || water.surfaceFlowCount != 0
        || std::any_of(water.ripples.begin(), water.ripples.end(),
            [](const auto& ripple) { return ripple.amplitude > 0.0f; })
        || !scene::IsWaterSurfaceSupported(water, world)) {
        return NO_LIMIT;
    }
    // 波の上限は、またぐ波頭を含む。全体の問い合わせと同じ水面高さと濡れ判定のしきい値へ丸める。
    return static_cast<float>(static_cast<double>(world.worldPosition.y) + water.SurfaceHeightBound()) + 0.15f;
}

std::optional<scene::WorldCellBounds> TerrainRefreshBounds(const scene::WorldPcgProfile& profile,
    std::span<const scene::WorldCellBounds> edits)
{
    float margin = 0.0f;
    bool needsFullVolume = false;
    for (const auto& rule : profile.rules) {
        const float water = rule.maxWaterDistance < 1000000.0f ? rule.maxWaterDistance : rule.minWaterDistance + rule.waterFade;
        const float path = rule.maxPathDistance < 1000000.0f ? rule.maxPathDistance : rule.minPathDistance + rule.pathFade;
        const float habitat = (std::max)({water, path, rule.maxCliffDistance, rule.useWaterLevel ? 128.0f : 0.0f,
            rule.UsesNearRelief() ? 16.0f : 0.0f, rule.UsesFarRelief() ? 64.0f : 0.0f});
        margin = (std::max)(margin, habitat + rule.embedDepth + rule.embedJitter);
        needsFullVolume |= rule.minSpacing > 0.0f || !rule.neighborRule.empty()
            || !rule.competitionGroup.empty() || !rule.canopyGroup.empty();
    }
    std::optional<scene::WorldCellBounds> region;
    for (auto edit : edits) {
        edit.min.x -= margin;
        edit.min.z -= margin;
        edit.max.x += margin;
        edit.max.z += margin;
        if (!IntersectsXZ(edit, profile.bounds)) {
            continue;
        }
        // 貪欲な間隔取りと依存するルールは、編集した近傍の外の配置まで変えうる。
        if (needsFullVolume) {
            return profile.bounds;
        }
        if (region) {
            IncludeXZ(*region, edit);
        } else {
            region = edit;
        }
    }
    if (!region) {
        return {};
    }
    if (profile.maxPlacementsPerCell) {
        // 保持する行を混ぜる前に、予算セル全体を元の候補と比べて順位づける。
        const scene::WorldCellGrid grid{profile.grid.origin, scene::VEGETATION_BUDGET_CELL_SIZE};
        scene::WorldCellId first, last;
        if (!scene::TryLocateWorldCell(grid, region->min, first) || !scene::TryLocateWorldCell(grid, region->max, last)) {
            return profile.bounds;
        }
        region->min = scene::WorldCellFootprint(grid, first).min;
        region->max = scene::WorldCellFootprint(grid, last).max;
    }
    region->min.x = (std::max)(region->min.x, profile.bounds.min.x);
    region->min.z = (std::max)(region->min.z, profile.bounds.min.z);
    region->max.x = (std::min)(region->max.x, profile.bounds.max.x);
    region->max.z = (std::min)(region->max.z, profile.bounds.max.z);
    return region;
}

} // namespace world_pcg_authoring
} // namespace fbzz::editor
