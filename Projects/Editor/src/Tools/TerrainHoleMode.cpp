/// @file    TerrainHoleMode.cpp
/// @brief   地形の穴 (Cut / Fill) のブラシ適用とパネル表示の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHoleMode.hpp"
#include "TerrainStrokeRecorder.hpp"
#include "TerrainToolWidgets.hpp"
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
#include <Editor/UI/Localization.hpp>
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

TerrainHoleMode::TerrainHoleMode(TerrainToolState& state)
    : m_state(state)
{
}

std::string TerrainHoleMode::StatusLabel() const
{
    return m_fill ? "Fill Hole" : "Cut Hole";
}

void TerrainHoleMode::DrawContent(scene::Scene& scene)
{
    ImGui::TextDisabled("%s", LOCT("Hole Brush"));
    if (ImGui::RadioButton(LOC("Cut"), !m_fill)) {
        m_fill = false;
    }
    ImGui::SameLine();
    if (ImGui::RadioButton(LOC("Fill"), m_fill)) {
        m_fill = true;
    }
    ImGui::TextDisabled("%s", LOCT("Ctrl+drag: invert. Cells whose centre is inside the brush change."));

    const scene::TerrainComponent* referenceTerrain = nullptr;
    if (m_state.hitTerrain) {
        referenceTerrain = m_state.hitTerrain->GetComponent<scene::TerrainComponent>();
    }
    if (!referenceTerrain) {
        referenceTerrain = TerrainToolFirstTerrain(scene, nullptr);
    }
    if (referenceTerrain) {
        ImGui::Text(LOCT("Hole cells: %zu / %zu"), referenceTerrain->CountHoles(), referenceTerrain->CellCount());
    }
}

bool TerrainHoleMode::ApplyDab(const TerrainDabInput& input)
{
    // Ctrl+drag で Cut / Fill を一時的に反転する。
    const bool fill = IsFilling(input.ctrlHeld);
    bool changed = false;
    scene::Scene& scene = input.scene;
    for (scene::EntityID eid : scene.GetEntities<scene::TerrainComponent>()) {
        auto* go = scene.GetGameObject(eid);
        auto* tc = scene.GetComponent<scene::TerrainComponent>(eid);
        if (!go || !tc || !tc->enabled || tc->heightData.empty()) {
            continue;
        }
        const math::Vector3 localN = ToTerrainLocal(go->transform, input.hitWorld);
        if (!BrushOverlapsTerrainXZ(*tc, localN, input.brush.radius)) {
            continue;
        }
        auto& snapshot = input.stroke.CaptureBefore(*go, *tc);
        // 穴は三角形の有無なのでメッシュを作り直す。コライダーは確定時に 1 回。
        const bool malformedHoles = !tc->holeData.empty() && tc->holeData.size() != tc->CellCount();
        scene::TerrainHeightRegion edited;
        if (ApplyTerrainHole(*tc, localN, input.brush, !fill, &edited)) {
            snapshot.Include(edited, TerrainStrokeRecorder::Channel::HOLES);
            if (malformedHoles) {
                tc->heightDirty = true;
            } else {
                tc->RequestHolePreview({edited.minX, edited.minZ, edited.maxX - 1, edited.maxZ - 1});
            }
            changed = true;
        }
    }
    return changed;
}

} // namespace fbzz::editor
