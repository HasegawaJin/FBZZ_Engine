/// @file    WorldPcgAuthoring_TerrainRefresh.cpp
/// @brief   地形編集に合わせた PCG の再生成。編集範囲の収集と、地形コマンドに PCG の再生成を束ねる Undo 履歴。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#include "WorldPcgAuthoringInternal.hpp"

namespace fbzz::editor {
namespace {

bool CanRefreshTerrainPcg(const scene::GameObject& owner)
{
    const auto& scene = *owner.GetScene();
    return owner.activeInHierarchy() && !owner.IsRuntimeGenerated()
        && !scene.GetEntities<scene::WorldPcgVolumeComponent>().empty()
        && !scene.GetEntities<scene::WorldPcgGeneratedComponent>().empty();
}

scene::WorldCellBounds EmptyXZBounds()
{
    constexpr auto INF = std::numeric_limits<float>::infinity();
    return {{INF, 0, INF}, {-INF, 0, -INF}};
}

void IncludeTerrainWorldPoint(scene::WorldCellBounds& bounds, const scene::Transform& world, const math::Vector3& local)
{
    const auto point = ToTerrainWorld(world, local);
    world_pcg_authoring::IncludeXZ(bounds, {point, point});
}

void AppendTerrainPcgBounds(const scene::Transform& world, const scene::TerrainComponent& terrain,
    const scene::TerrainHeightRegion& region, bool includeExtraSurface, std::vector<scene::WorldCellBounds>& bounds)
{
    if (!terrain.enabled) {
        return;
    }
    auto result = EmptyXZBounds();
    if (!region.Empty()) {
        const float height = std::abs(terrain.maxHeight);
        for (const int x : {region.minX, region.maxX})
            for (const int z : {region.minZ, region.maxZ})
                for (const float y : {-height, height}) {
                    IncludeTerrainWorldPoint(result, world, {x * terrain.cellSize, y, z * terrain.cellSize});
                }
    }
    if (includeExtraSurface)
        for (const auto& point : terrain.surfacePositions) {
            IncludeTerrainWorldPoint(result, world, point);
        }
    if (!math::IsFinite(result.min) || !math::IsFinite(result.max)) {
        return;
    }
    // 地形の問い合わせは外縁の標本点を受け付けるが、PCG の範囲は半開区間。
    result.max.x = std::nextafter(result.max.x, std::numeric_limits<float>::infinity());
    result.max.z = std::nextafter(result.max.z, std::numeric_limits<float>::infinity());
    bounds.push_back(result);
}

template<typename T>
void IncludeTerrainArrayDiff(const std::vector<T>& before, const std::vector<T>& after,
    int width, int rows, int stride, scene::TerrainHeightRegion& region)
{
    const auto rowSize = static_cast<std::size_t>(width) * stride;
    if (before.size() != after.size()) {
        region.Include({0, 0, width - 1, rows - 1});
        return;
    }
    if (before.empty() || before.size() != rowSize * rows) {
        return;
    }
    for (int z = 0; z < rows; ++z) {
        const auto* oldRow = before.data() + z * rowSize;
        const auto* newRow = after.data() + z * rowSize;
        if (std::memcmp(oldRow, newRow, rowSize * sizeof(T)) == 0) {
            continue;
        }
        for (int x = 0; x < width; ++x)
            if (std::memcmp(oldRow + x * stride, newRow + x * stride, stride * sizeof(T)) != 0) {
                region.Include({x, z, x, z});
            }
    }
}

struct TerrainPcgHistory {
    EditorContext& context; ///< 所属するエディターコンテキスト。
    std::unique_ptr<ICommand> terrain; ///< 地形の変更コマンド。
    std::vector<std::unique_ptr<world_pcg_authoring::PcgCommand>> generated; ///< 地形に合わせて生成した PCG のコマンド。

    bool Apply(bool redo, std::string& reason)
    {
        const auto transition = [](ICommand& command, bool forward, std::string& diagnostic) {
            return forward ? command.TryExecute(diagnostic) : command.TryUndo(diagnostic);
        };
        for (const auto& command : generated)
            if (!command->ValidateHistory(reason)) {
                return false;
            }
        if (generated.size() == 1) {
            // 地形の編集は PCG の所有者を編集しない。dirty のコールバックは、両方の編集を適用し終えるまで遅らせる。
            bool markedDirty = false;
            auto markSceneDirty = std::exchange(context.markSceneDirty, [&] { markedDirty = true; });
            bool applied = transition(*terrain, redo, reason);
            if (applied && !generated.front()->ApplyValidated(redo, reason)) {
                std::string rollbackReason;
                if (!transition(*terrain, !redo, rollbackReason))
                    FBZZ_LOG_ERROR("Terrain history rollback failed: %s", rollbackReason.c_str());
                applied = false;
            }
            context.markSceneDirty = std::move(markSceneDirty);
            if (markedDirty && context.markSceneDirty) {
                context.markSceneDirty();
            }
            return applied;
        }
        if (!transition(*terrain, redo, reason)) {
            return false;
        }
        const auto at = [&](std::size_t i) -> ICommand& {
            return *generated[redo ? i : generated.size() - 1 - i];
        };
        std::size_t applied = 0;
        for (; applied < generated.size(); ++applied)
            if (!transition(at(applied), redo, reason)) {
                break;
            }
        if (applied == generated.size()) {
            return true;
        }
        std::string rollbackReason;
        while (applied > 0)
            if (!transition(at(--applied), !redo, rollbackReason))
                FBZZ_LOG_ERROR("PCG terrain history rollback failed: %s", rollbackReason.c_str());
        if (!transition(*terrain, !redo, rollbackReason))
            FBZZ_LOG_ERROR("Terrain history rollback failed: %s", rollbackReason.c_str());
        return false;
    }
};

} // namespace

void CollectTerrainPcgBounds(const scene::GameObject& owner, const scene::TerrainComponent& terrain,
    const scene::TerrainHeightRegion& edited, std::vector<scene::WorldCellBounds>& bounds)
{
    if (!CanRefreshTerrainPcg(owner) || edited.Empty()) {
        return;
    }
    scene::Transform world;
    if (!world_pcg_authoring::ReadWorld(owner, world)) {
        return;
    }
    // 補間した法線は、編集した標本の両側の隣接頂点を使う。
    const scene::TerrainHeightRegion padded{(std::max)(0, edited.minX - 2), (std::max)(0, edited.minZ - 2),
        (std::min)(terrain.columns - 1, edited.maxX + 2), (std::min)(terrain.rows - 1, edited.maxZ + 2)};
    AppendTerrainPcgBounds(world, terrain, padded, false, bounds);
}

void CollectTerrainPcgBounds(const scene::GameObject& owner, const scene::TerrainComponent& before,
    const scene::TerrainComponent& after, std::vector<scene::WorldCellBounds>& bounds)
{
    if (!CanRefreshTerrainPcg(owner) || (!before.enabled && !after.enabled)) {
        return;
    }
    if (before.enabled != after.enabled || before.columns != after.columns || before.rows != after.rows
        || before.cellSize != after.cellSize || before.maxHeight != after.maxHeight
        || before.layerMaterials != after.layerMaterials || before.surfaceIndices != after.surfaceIndices
        || before.surfacePositions != after.surfacePositions) {
        scene::Transform world;
        if (!world_pcg_authoring::ReadWorld(owner, world)) {
            return;
        }
        AppendTerrainPcgBounds(world, before, {0, 0, before.columns - 1, before.rows - 1}, true, bounds);
        AppendTerrainPcgBounds(world, after, {0, 0, after.columns - 1, after.rows - 1}, true, bounds);
        return;
    }
    if (after.columns < 2 || after.rows < 2) {
        return;
    }
    scene::TerrainHeightRegion changed;
    IncludeTerrainArrayDiff(before.heightData, after.heightData, after.columns, after.rows, 1, changed);
    IncludeTerrainArrayDiff(before.splatIndices, after.splatIndices, after.columns, after.rows, scene::TERRAIN_SPLAT_SLOTS, changed);
    IncludeTerrainArrayDiff(before.splatWeights, after.splatWeights, after.columns, after.rows, scene::TERRAIN_SPLAT_SLOTS, changed);
    IncludeTerrainArrayDiff(before.holeData, after.holeData, after.columns - 1, after.rows - 1, 1, changed);
    CollectTerrainPcgBounds(owner, after, changed, bounds);
}

std::unique_ptr<ICommand> RefreshTerrainPcg(OpContext& context, std::span<const scene::WorldCellBounds> bounds,
    std::unique_ptr<ICommand> terrainCommand)
{
    if (bounds.empty() || !context.undo.IsRecordingEnabled() || !world_pcg_authoring::Editable(context.ctx)) {
        return terrainCommand;
    }
    FBZZ_PROFILE_SCOPE("WorldPcg::RefreshTerrain");
    auto& scene = *context.ctx.activeScene;
    std::unordered_set<std::string_view> generatedVolumes;
    for (const auto id : scene.GetEntities<scene::WorldPcgGeneratedComponent>()) {
        const auto* metadata = scene.GetComponent<scene::WorldPcgGeneratedComponent>(id);
        if (metadata) {
            generatedVolumes.insert(metadata->volumeId);
        }
    }
    std::vector<std::string> volumes;
    for (const auto id : scene.GetEntities<scene::WorldPcgVolumeComponent>()) {
        const auto* owner = scene.GetGameObject(id);
        const auto* volume = scene.GetComponent<scene::WorldPcgVolumeComponent>(id);
        if (owner && owner->activeInHierarchy() && !owner->IsRuntimeGenerated() && volume && volume->enabled
            && generatedVolumes.contains(owner->instanceId)) {
            volumes.push_back(owner->instanceId);
        }
    }
    std::sort(volumes.begin(), volumes.end());
    std::vector<std::unique_ptr<world_pcg_authoring::PcgCommand>> generated;
    for (const auto& volume : volumes) {
        OpArgs args;
        args.Set("volume", volume);
        args.Set("maxPoints", 0);
        std::unique_ptr<world_pcg_authoring::PcgCommand> command;
        auto result = world_pcg_authoring::BakePcg(context, args, bounds, &command);
        if (!result.ok) {
            FBZZ_LOG_WARN("Terrain PCG refresh for volume %s: %s (%s)", volume.c_str(), result.message.c_str(), result.errorCode.c_str());
            continue;
        }
        if (command) {
            generated.push_back(std::move(command));
        }
    }
    if (generated.empty()) {
        return terrainCommand;
    }
    const auto description = terrainCommand->GetDescription();
    const auto history = std::make_shared<TerrainPcgHistory>(context.ctx, std::move(terrainCommand), std::move(generated));
    return std::make_unique<CheckedLambdaCommand>(description, [history](std::string& reason) { return history->Apply(true, reason); }, [history](std::string& reason) { return history->Apply(false, reason); });
}
} // namespace fbzz::editor
