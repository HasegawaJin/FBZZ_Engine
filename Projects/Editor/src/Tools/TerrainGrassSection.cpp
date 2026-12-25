/// @file    TerrainGrassSection.cpp
/// @brief   草の設定と草の層を塗るブラシのパネルの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainGrassSection.hpp"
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

int TerrainGrassSection::ResolvePaintLayer(bool erasing, int eraseLayer, int fiberLayer, int layerCount)
{
    const int layer = erasing ? eraseLayer : fiberLayer;
    if (layer < 0 || layer >= layerCount) {
        return -1;
    }
    // 草を消すとき、消した先が草の層自身だと何も変わらないので塗らない。
    if (erasing && layer == fiberLayer) {
        return -1;
    }
    return layer;
}

void TerrainGrassSection::DrawSetupControls(EditorContext& context, scene::GameObject* target)
{
    ImGui::SeparatorText(LOC("Grass on the Grass Layer"));
    ImGui::TextDisabled("%s", LOCT("Grass material (.mat)"));
    TerrainToolPathField("##grassMaterial", m_material, sizeof(m_material));
    ImGui::SliderFloat(LOC("Grass Density [/local m2]"), &m_density, 0.001f, 8.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
    ImGui::DragFloat(LOC("Grass Width [local m]"), &m_bladeWidth, 0.001f, 0.001f, 0.5f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(LOC("Grass Distance [world m]"), &m_distance, 1.0f, 1.0f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    widgets::TextWrapped("%s", LOCT("Grass is created around each view. Display distance and density control the local budget (up to 500,000 candidates per view)."));
    OpArgs grass;
    grass.Set("node", target ? target->instanceId : std::string{});
    grass.Set("material", std::string(m_material));
    grass.Set("terrainLayer", m_grassLayer);
    grass.Set("density", m_density);
    grass.Set("bladeWidth", m_bladeWidth);
    grass.Set("lodFar", m_distance);
    ImGui::BeginDisabled(!target || !CanInvokeOperator(context, "terrain.grass.setup", grass));
    if (ImGui::Button(LOC("Enable Grass on Layer"), { -1.0f, 0.0f })) {
        const auto result = InvokeOperator(context, "terrain.grass.setup", grass);
        m_status = TerrainToolOpStatus(result);
        if (result.ok)
            if (const auto* count = result.data.Find("candidateWindowUpperBound")) {
                m_status += " (up to " + std::to_string(count->AsInt()) + " candidates per view)";
            }
    }
    ImGui::EndDisabled();
    TerrainToolStatus(m_status);
}

void TerrainGrassSection::DrawPaintContent(EditorContext& context, scene::GameObject* object)
{
    if (!object) {
        return;
    }
    const auto* terrain = object->GetComponent<scene::TerrainComponent>();
    if (!terrain || terrain->LayerCount() == 0) {
        widgets::TextWrapped("%s", LOCT("Add a terrain material layer in the Inspector to paint grass."));
        return;
    }
    const auto* fiber = object->GetComponent<scene::FiberComponent>();
    if (!fiber || !fiber->m_enabled || fiber->m_terrainLayer < 0 || fiber->m_terrainLayer >= terrain->LayerCount()) {
        m_grassLayer = std::clamp(m_grassLayer, 0, terrain->LayerCount() - 1);
        TerrainToolLayerCombo("Grass Layer", terrain, m_grassLayer);
        TerrainToolPathField("##paintGrassMaterial", m_material, sizeof(m_material));
        OpArgs args;
        args.Set("node", object->instanceId);
        args.Set("terrainLayer", m_grassLayer);
        args.Set("material", std::string(m_material));
        args.Set("density", m_density);
        args.Set("bladeWidth", m_bladeWidth);
        args.Set("lodFar", m_distance);
        ImGui::BeginDisabled(!CanInvokeOperator(context, "terrain.grass.setup", args));
        if (ImGui::Button(LOC("Enable Grass Painting"))) {
            m_status = TerrainToolOpStatus(InvokeOperator(context, "terrain.grass.setup", args));
        }
        ImGui::EndDisabled();
    } else {
        const int layer = fiber->m_terrainLayer;
        ImGui::Text(LOCT("Grass layer %d  %s"), layer, TerrainToolLayerDisplayName(terrain->layerMaterials[layer]));
        if (ImGui::RadioButton(LOC("Grow"), !m_erase)) {
            m_erase = false;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton(LOC("Erase"), m_erase)) {
            m_erase = true;
        }
        TerrainToolLayerCombo("Erase Into", terrain, m_eraseLayer);
        widgets::TextWrapped("%s", LOCT("Grass follows its painted layer. Choose another layer to erase into. Ctrl+drag inverts Grow / Erase."));
    }
    TerrainToolStatus(m_status);
}

} // namespace fbzz::editor
