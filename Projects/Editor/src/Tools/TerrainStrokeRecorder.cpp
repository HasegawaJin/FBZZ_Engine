/// @file    TerrainStrokeRecorder.cpp
/// @brief   ストロークの変更前の記録と、確定時の差分 Undo の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-layers.md
#include "TerrainStrokeRecorder.hpp"
#include "TerrainAuthoring.hpp"
#include "TerrainHistory.hpp"
#include "TerrainScatter.hpp"
#include "WorldAuthoring.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/Terrain/TerrainHeightMapLoader.hpp>
#include <Graphics/Frame/View/Camera.hpp>
#include <Math/LinearAlgebra/Matrix4.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <imgui.h>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

namespace {

template<typename T>
struct TerrainStrokeValue {
    std::size_t index; ///< 値の配列内での要素番号。
    T alternate; ///< 入れ替え用の値。適用するたびに現在値と交換する。
};

template<typename T, typename Row>
void CaptureTerrainStrokeValues(const TerrainHistoryBlocks<T>& before, const std::vector<T>& current, int columns, int rows,
    int stride, const std::vector<Row>& edited, std::vector<TerrainStrokeValue<T>>& patch)
{
    if (columns <= 0 || rows <= 0 || before.size != static_cast<std::size_t>(columns) * rows * stride) {
        return;
    }
    const auto rowCount = (std::min)(edited.size(), static_cast<std::size_t>(rows));
    for (std::size_t z = 0; z < rowCount; ++z) {
        const auto& row = edited[z];
        if (row.minX > row.maxX) {
            continue;
        }
        const auto count = ((std::min)(row.maxX, columns - 1) - row.minX + 1) * stride;
        const auto base = (z * columns + row.minX) * stride;
        for (int i = 0; i < count; ++i) {
            const auto index = base + i;
            const auto oldValue = before.At(index);
            if (oldValue != current[index]) {
                patch.push_back({index, oldValue});
            }
        }
    }
}

template<typename T>
void ApplyTerrainStrokeValues(std::vector<T>& target, std::vector<TerrainStrokeValue<T>>& patch)
{
    for (auto& edit : patch) {
        std::swap(target[edit.index], edit.alternate);
    }
}

scene::GameObject* ResolveStrokeOwner(scene::Scene& scene, scene::EntityID entity, const std::string& guid,
    std::uint64_t lifetime)
{
    auto* owner = scene.GetGameObject(entity);
    if (!owner || owner->instanceId != guid) {
        // 操作が捕捉した対象を置き換えたり名前を変えたりしていても、同一性を確かめる。
        owner = scene.FindByGuid(guid);
    }
    return owner && scene.GetComponentLifetime<scene::TerrainComponent>(owner->GetID()) == lifetime ? owner : nullptr;
}

} // namespace

struct TerrainStrokeEdit {
    std::string instanceId; ///< 対象インスタンスの ID。
    std::uint64_t lifetime; ///< 地形コンポーネントの寿命。
    scene::EntityID entity; ///< 対象のエンティティ。
    std::shared_ptr<const TerrainHistorySnapshot> expected, alternate; ///< Undo と Redo で期待する地形の状態と、入れ替える側の状態。
    std::vector<TerrainStrokeValue<float>> heights; ///< 高さの差分。
    std::vector<TerrainStrokeValue<std::uint8_t>> splatIndices; ///< スプラット層番号の差分。
    std::vector<TerrainStrokeValue<std::uint8_t>> splatWeights; ///< スプラット重みの差分。
    std::vector<TerrainStrokeValue<std::uint8_t>> holes; ///< 穴の差分。
    scene::TerrainHeightRegion heightRegion, splatRegion, holeRegion; ///< 高さ、スプラット、穴の変更範囲。
    bool whole = false; ///< 地形全体を保存しているか。

    TerrainStrokeEdit(TerrainStrokeRecorder::Snapshot&& snapshot, const scene::TerrainComponent& current)
        : instanceId(std::move(snapshot.instanceId)), lifetime(snapshot.lifetime), entity(snapshot.entity),
          alternate(std::move(snapshot.before)), heightRegion(snapshot.heightRegion),
          splatRegion(snapshot.splatRegion), holeRegion(snapshot.holeRegion)
    {
        FBZZ_PROFILE_SCOPE("TerrainTool::CaptureStrokeEdits");
        const int columns = current.columns, rows = current.rows;
        if (!TerrainAuthoringMetadataEqual(alternate->metadata, current)
            || alternate->heights.size != current.heightData.size()
            || alternate->indices.size != current.splatIndices.size()
            || alternate->weights.size != current.splatWeights.size()
            || alternate->holes.size != current.holeData.size()) {
            whole = true;
            expected = std::make_shared<TerrainHistorySnapshot>(current, lifetime, alternate.get());
            return;
        }
        constexpr int SPLAT_SLOTS = scene::TERRAIN_SPLAT_SLOTS;
        const auto& heightRows = snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::HEIGHT)];
        const auto& splatRows = snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::SPLAT)];
        const auto& holeRows = snapshot.rows[static_cast<std::size_t>(TerrainStrokeRecorder::Channel::HOLES)];
        CaptureTerrainStrokeValues(alternate->heights, current.heightData, columns, rows, 1, heightRows, heights);
        CaptureTerrainStrokeValues(alternate->indices, current.splatIndices, columns, rows, SPLAT_SLOTS, splatRows, splatIndices);
        CaptureTerrainStrokeValues(alternate->weights, current.splatWeights, columns, rows, SPLAT_SLOTS, splatRows, splatWeights);
        CaptureTerrainStrokeValues(alternate->holes, current.holeData, columns - 1, rows - 1, 1, holeRows, holes);
        if (Empty()) {
            return;
        }
        auto next = std::make_shared<TerrainHistorySnapshot>(*alternate);
        next->heights.Apply(heights, [&](const auto& edit) { return current.heightData[edit.index]; });
        next->indices.Apply(splatIndices, [&](const auto& edit) { return current.splatIndices[edit.index]; });
        next->weights.Apply(splatWeights, [&](const auto& edit) { return current.splatWeights[edit.index]; });
        next->holes.Apply(holes, [&](const auto& edit) { return current.holeData[edit.index]; });
        expected = std::move(next);
    }

    /// @brief 記録した変更が無いか。
    /// @return 地形全体の保存も差分も無ければ true。
    [[nodiscard]] bool Empty() const
    {
        return !whole && heights.empty() && splatIndices.empty() && splatWeights.empty() && holes.empty();
    }

    void Apply(scene::TerrainComponent& target, bool geometry)
    {
        if (whole) {
            ApplyTerrainAuthoringSnapshot(target, alternate->Materialize(), geometry);
            std::swap(expected, alternate);
            return;
        }
        ApplyTerrainStrokeValues(target.heightData, heights);
        ApplyTerrainStrokeValues(target.splatIndices, splatIndices);
        ApplyTerrainStrokeValues(target.splatWeights, splatWeights);
        ApplyTerrainStrokeValues(target.holeData, holes);
        std::swap(expected, alternate);
        if (!splatIndices.empty() || !splatWeights.empty()) {
            target.RequestSplatPreview(splatRegion);
        }
        if (geometry && (!holes.empty() || !heights.empty())) {
            if (!holes.empty()) {
                target.RequestHolePreview({holeRegion.minX, holeRegion.minZ, holeRegion.maxX - 1, holeRegion.maxZ - 1});
            }
            if (!heights.empty()) {
                target.RequestHeightPreview(heightRegion);
            }
            target.colliderDirty = true;
        }
    }
};

bool TerrainStrokeRecorder::SyncSceneGeneration(std::uint64_t generation)
{
    if (m_sceneGeneration == generation) {
        return false;
    }
    m_sceneGeneration = generation;
    ClearSnapshots();
    m_baselines.clear();
    m_active = false;
    return true;
}

TerrainStrokeRecorder::Snapshot& TerrainStrokeRecorder::CaptureBefore(scene::GameObject& go, const scene::TerrainComponent& terrain)
{
    const auto [found, inserted] = m_indices.try_emplace(go.instanceId, m_snapshots.size());
    if (!inserted) {
        return m_snapshots[found->second];
    }
    FBZZ_PROFILE_SCOPE("TerrainTool::CaptureStroke");
    const bool invalidHeight = terrain.heightData.size() != terrain.VertexCount();
    const bool invalidHoles = !terrain.holeData.empty() && terrain.holeData.size() != terrain.CellCount();
    const auto lifetime = go.GetScene()->GetComponentLifetime<scene::TerrainComponent>(go.GetID());
    const auto previous = m_baselines.find(go.instanceId);
    const auto baseline = previous == m_baselines.end() ? nullptr : previous->second.lock();
    const auto* compatible = baseline && baseline->lifetime == lifetime ? baseline.get() : nullptr;
    return m_snapshots.emplace_back(TerrainStrokeRecorder::Snapshot{go.instanceId,
        std::make_shared<TerrainHistorySnapshot>(terrain, lifetime, compatible), lifetime, go.GetID(),
        {}, {}, {}, {}, invalidHeight || invalidHoles, {}});
}

void TerrainStrokeRecorder::ClearSnapshots()
{
    m_snapshots.clear();
    m_indices.clear();
}

void TerrainStrokeRecorder::BeginIfIdle()
{
    if (m_active) {
        return;
    }
    ClearSnapshots();
    m_active = true;
    m_step   = 0;
}

void TerrainStrokeRecorder::Snapshot::Include(const scene::TerrainHeightRegion& region, Channel channel)
{
    if (region.Empty()) {
        return;
    }
    edited.Include(region);
    switch (channel) {
    case TerrainStrokeRecorder::Channel::HEIGHT:
        heightRegion.Include(region);
        break;
    case TerrainStrokeRecorder::Channel::SPLAT:
        splatRegion.Include(region);
        break;
    case TerrainStrokeRecorder::Channel::HOLES:
        holeRegion.Include(region);
        break;
    case TerrainStrokeRecorder::Channel::COUNT:
        assert(false);
        return;
    }
    auto& changedRows = rows[static_cast<std::size_t>(channel)];
    if (changedRows.size() <= static_cast<std::size_t>(region.maxZ)) {
        changedRows.resize(static_cast<std::size_t>(region.maxZ) + 1);
    }
    for (int z = region.minZ; z <= region.maxZ; ++z) {
        auto& row = changedRows[static_cast<std::size_t>(z)];
        if (row.minX > row.maxX) {
            row = {region.minX, region.maxX};
        } else {
            row.minX = (std::min)(row.minX, region.minX);
            row.maxX = (std::max)(row.maxX, region.maxX);
        }
    }
}

void TerrainStrokeRecorder::Commit(EditorContext& context, const char* undoLabel, bool rebuildCollider)
{
    FBZZ_PROFILE_SCOPE("TerrainTool::CommitStroke");
    auto& scene = *context.activeScene;
    std::erase_if(m_snapshots, [](const TerrainStrokeRecorder::Snapshot& snapshot) { return snapshot.edited.Empty(); });
    if (rebuildCollider) {
        for (const TerrainStrokeRecorder::Snapshot& snapshot : m_snapshots) {
            if (auto* target = ResolveStrokeOwner(scene, snapshot.entity, snapshot.instanceId, snapshot.lifetime))
                if (auto* component = target->GetComponent<scene::TerrainComponent>()) {
                    component->colliderDirty = true;
                }
        }
    }
    if (context.undoStack && !m_snapshots.empty()) {
        std::erase_if(m_baselines, [](const auto& entry) { return entry.second.expired(); });
        std::vector<scene::WorldCellBounds> pcgBounds;
        std::vector<TerrainStrokeEdit> edits;
        edits.reserve(m_snapshots.size());
        bool currentStroke = true;
        for (auto& snapshot : m_snapshots) {
            auto* target = ResolveStrokeOwner(scene, snapshot.entity, snapshot.instanceId, snapshot.lifetime);
            auto* component = target ? target->GetComponent<scene::TerrainComponent>() : nullptr;
            if (!component) {
                currentStroke = false;
                continue;
            }
            if (snapshot.fullPcgBounds) {
                CollectTerrainPcgBounds(*target, snapshot.before->Materialize(), *component, pcgBounds);
            }
            auto& edit = edits.emplace_back(std::move(snapshot), *component);
            if (edit.Empty()) {
                edits.pop_back();
                continue;
            }
            m_baselines[edit.instanceId] = edit.expected;
            if (!snapshot.fullPcgBounds) {
                CollectTerrainPcgBounds(*target, *component, snapshot.edited, pcgBounds);
            }
        }
        if (!currentStroke) {
            pcgBounds.clear();
        }

        if (!edits.empty() || !currentStroke) {
            const auto history = std::make_shared<std::vector<TerrainStrokeEdit>>(std::move(edits));
            auto* editorContext = &context;
            const auto generation = scene.GetRenderSceneGeneration();
            auto apply = [editorContext, generation, rebuildCollider, history, currentStroke](std::string& reason) {
                auto* currentScene = editorContext->activeScene;
                if (!currentScene || currentScene->GetRenderSceneGeneration() != generation) {
                    reason = "The scene in which the terrain was edited changed.";
                    return false;
                }
                if (!currentStroke) {
                    reason = "The target terrain changed during the stroke.";
                    return false;
                }
                std::vector<scene::TerrainComponent*> targets;
                targets.reserve(history->size());
                // 複数地形にまたがるストロークは、全対象の寿命を確認してから一括で復元する。
                for (const auto& edit : *history) {
                    auto* owner = ResolveStrokeOwner(*currentScene, edit.entity, edit.instanceId, edit.lifetime);
                    auto* target = owner ? owner->GetComponent<scene::TerrainComponent>() : nullptr;
                    if (!target) {
                        reason = "The target terrain of the stroke was deleted or replaced.";
                        return false;
                    }
                    if (!edit.expected->Matches(*target)) {
                        reason = "The target terrain of the stroke was changed by another operation.";
                        return false;
                    }
                    targets.push_back(target);
                }
                for (std::size_t i = 0; i < targets.size(); ++i) {
                    (*history)[i].Apply(*targets[i], rebuildCollider);
                }
                if (editorContext->markSceneDirty) {
                    editorContext->markSceneDirty();
                }
                reason.clear();
                return true;
            };
            auto command = std::make_unique<CheckedLambdaCommand>(undoLabel, apply, apply);
            OpContext opContext{context, *context.undoStack};
            context.undoStack->Push(RefreshTerrainPcg(opContext, pcgBounds, std::move(command)));
        }
    }
    ClearSnapshots();
    m_active = false;
}

} // namespace fbzz::editor
