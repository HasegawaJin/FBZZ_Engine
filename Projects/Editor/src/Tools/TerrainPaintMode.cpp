/// @file    TerrainPaintMode.cpp
/// @brief   地形の塗り (地面マテリアル層・草の層) のブラシ適用とパネル表示の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-layers.md
#include "TerrainPaintMode.hpp"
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

TerrainPaintMode::TerrainPaintMode(TerrainToolState& state)
    : m_state(state)
{
}

void TerrainPaintMode::SetLayer(std::uint32_t layer)
{
    m_layer = layer;
    m_state.paintTarget = TerrainPaintTarget::Materials;
}

std::string TerrainPaintMode::StatusLabel() const
{
    if (m_state.paintTarget == TerrainPaintTarget::Grass) {
        return "Grass";
    }
    if (m_state.paintTarget == TerrainPaintTarget::Instances) {
        return "Placement Brush";
    }
    if (m_state.paintTarget == TerrainPaintTarget::HeightMap) {
        return "HeightMap Stamp";
    }
    return "Layer " + std::to_string(m_layer);
}

void TerrainPaintMode::DrawTargetCombo(EditorContext& context, TerrainStrokeRecorder& stroke)
{
    constexpr const char* targets[] = {"Ground Materials", "Fiber Grass Layer", "Objects", "HeightMap Stamp"};
    int target = static_cast<int>(m_state.paintTarget);
    if (widgets::ItemCombo(LOC("Paint"), &target, targets, IM_ARRAYSIZE(targets))) {
        if (stroke.IsActive()) {
            stroke.Commit(context, "Paint Terrain", false);
        }
        m_state.paintTarget = static_cast<TerrainPaintTarget>(target);
    }
}

void TerrainPaintMode::DrawMaterialLayers(scene::Scene& scene)
{
    const scene::TerrainComponent* referenceTerrain = nullptr;
    if (m_state.hitTerrain) {
        referenceTerrain = m_state.hitTerrain->GetComponent<scene::TerrainComponent>();
    }
    if (!referenceTerrain) {
        referenceTerrain = TerrainToolFirstTerrain(scene, nullptr);
    }

    ImGui::TextDisabled("%s", LOCT("Splat Layer"));
    if (!referenceTerrain) {
        ImGui::TextDisabled("%s", LOCT("No terrain in scene."));
        return;
    }

    // 層 0 枚の地形も «白い既定層» 1 枚として塗れる。
    const int layerCount = std::max(referenceTerrain->LayerCount(), 1);
    m_layer = std::min(m_layer, static_cast<uint32_t>(layerCount - 1));

    constexpr int kVisibleRows = 8;
    const float rowHeight = ImGui::GetFrameHeightWithSpacing();
    const float listHeight = rowHeight * static_cast<float>(std::min(layerCount, kVisibleRows)) + 4.0f;
    ImGui::BeginChild("##TerrainPaintLayers", { 0.0f, listHeight }, false);
    for (int i = 0; i < layerCount; ++i) {
        const bool active = static_cast<int>(m_layer) == i;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::AccentActive));
        }
        std::string label = "Layer " + std::to_string(i) + "  ";
        label += i < referenceTerrain->LayerCount()
            ? TerrainToolLayerDisplayName(referenceTerrain->layerMaterials[static_cast<size_t>(i)])
            : "(default)";
        label += "##paintLayer" + std::to_string(i);
        if (ImGui::Button(label.c_str(), { -1.0f, 0.0f })) {
            m_layer = static_cast<uint32_t>(i);
        }
        if (active) {
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();
    ImGui::TextDisabled("%s", LOCT("Add or reorder layers in the Terrain Inspector."));
}

bool TerrainPaintMode::ApplyMaterialDab(const TerrainDabInput& input)
{
    const int layerCount = std::max(input.hitTerrain.LayerCount(), 1);
    const int paintLayer = std::min(static_cast<int>(m_layer), layerCount - 1);
    const std::string sourceMaterial = paintLayer < input.hitTerrain.LayerCount()
        ? input.hitTerrain.layerMaterials[static_cast<size_t>(paintLayer)]
        : std::string();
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
        // ヒットした Terrain は選択層をそのまま塗る。隣接 Terrain は層の並びが違い得るので material path で解決する。
        int layer = paintLayer;
        if (tc != &input.hitTerrain) {
            layer = ResolvePaintLayerForTerrain(*tc, sourceMaterial, paintLayer);
            if (layer < 0) {
                continue;
            }
        }
        auto& snapshot = input.stroke.CaptureBefore(*go, *tc);
        const auto edited = ApplyTerrainPaint(*tc, localN, input.brush, layer, input.dt);
        snapshot.Include(edited, TerrainStrokeRecorder::Channel::SPLAT);
        tc->RequestSplatPreview(edited);
        changed |= !edited.Empty();
    }
    return changed;
}

bool TerrainPaintMode::ApplyGrassDab(const TerrainDabInput& input, int grassLayer)
{
    auto& snapshot = input.stroke.CaptureBefore(input.hitObject, input.hitTerrain);
    const auto edited = ApplyTerrainPaint(input.hitTerrain, input.hitLocal, input.brush, grassLayer, input.dt);
    snapshot.Include(edited, TerrainStrokeRecorder::Channel::SPLAT);
    input.hitTerrain.RequestSplatPreview(edited);
    return !edited.Empty();
}

} // namespace fbzz::editor
