/// @file    TerrainSnapshotCommand.cpp
/// @brief   TerrainComponent の編集前後のスナップショットを Undo / Redo へ載せるコマンド。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include "TerrainSnapshotCommand.hpp"
#include "TerrainAuthoring.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <utility>

namespace fbzz::editor {

std::unique_ptr<ICommand> MakeTerrainSnapshotCommand(
    EditorContext& context,
    std::string    nodeId,
    scene::TerrainComponent before,
    scene::TerrainComponent after,
    std::string label, bool geometry)
{
    EditorContext* editorContext = &context;
    const auto generation = context.activeScene->GetRenderSceneGeneration();
    const auto* owner = context.activeScene->FindByGuid(nodeId);
    const auto lifetime = context.activeScene->GetComponentLifetime<scene::TerrainComponent>(owner->GetID());
    const auto apply = [editorContext, nodeId, generation, lifetime, geometry](const scene::TerrainComponent& snapshot,
        const scene::TerrainComponent& expected, std::string& reason) {
        if (editorContext->activeScene == nullptr || editorContext->activeScene->GetRenderSceneGeneration() != generation) {
            reason = "The scene being edited changed";
            return false;
        }
        scene::GameObject* go = editorContext->activeScene->FindByGuid(nodeId);
        if (go == nullptr || editorContext->activeScene->GetComponentLifetime<scene::TerrainComponent>(go->GetID()) != lifetime) {
            reason = "The target terrain was deleted or recreated";
            return false;
        }
        auto* terrain = go->GetComponent<scene::TerrainComponent>();
        if (terrain == nullptr) {
            reason = "There is no target terrain";
            return false;
        }
        if (!TerrainAuthoringValuesEqual(*terrain, expected)) {
            reason = "The edits of the target terrain have changed";
            return false;
        }
        ApplyTerrainAuthoringSnapshot(*terrain, snapshot, geometry);
        if (editorContext->markSceneDirty) {
            editorContext->markSceneDirty();
        }
        reason.clear();
        return true;
    };

    const auto snapshots = std::make_shared<std::pair<scene::TerrainComponent, scene::TerrainComponent>>(std::move(before), std::move(after));
    return std::make_unique<CheckedLambdaCommand>(
        std::move(label),
        [apply, snapshots](std::string& reason) { return apply(snapshots->second, snapshots->first, reason); },
        [apply, snapshots](std::string& reason) { return apply(snapshots->first, snapshots->second, reason); });
}

} // namespace fbzz::editor
