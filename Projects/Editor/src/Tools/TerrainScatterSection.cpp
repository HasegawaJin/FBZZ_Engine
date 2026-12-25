/// @file    TerrainScatterSection.cpp
/// @brief   配置の焼き込みセクションと配置ルールの共有設定の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainScatterSection.hpp"
#include "TerrainMapsSection.hpp"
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

void TerrainScatterSection::ResetForScene()
{
    m_scatterStatus.clear();
    m_scatterTargetId.clear();
}

void TerrainScatterSection::ExportTo(TerrainScatterSettings& out) const
{
    out.spacing = m_params.spacing;
    out.density = m_params.density;
    out.seed = static_cast<uint32_t>(m_params.seed);
    out.minHeight = m_params.minHeight;
    out.maxHeight = m_params.maxHeight;
    out.minSlope = m_params.minSlope;
    out.maxSlope = m_params.maxSlope;
    out.layer = m_params.layer;
    out.layerThreshold = m_params.layerThreshold;
    out.minScale = m_params.minScale;
    out.maxScale = m_params.maxScale;
    out.minYaw = m_params.minYaw;
    out.maxYaw = m_params.maxYaw;
    out.alignToNormal = m_params.orientation == 1;
    out.alignDownslope = m_params.orientation == 2;
    out.downslopeJitter = m_params.downslopeJitter;
    out.embedDepth = m_params.embedDepth;
    out.maxInstances = static_cast<uint32_t>(m_params.maxInstances);
}

void TerrainScatterSection::ImportFrom(const TerrainScatterSettings& settings)
{
    m_params.spacing = settings.spacing;
    m_params.density = settings.density;
    m_params.seed = static_cast<int>(settings.seed);
    m_params.minHeight = settings.minHeight;
    m_params.maxHeight = settings.maxHeight;
    m_params.minSlope = settings.minSlope;
    m_params.maxSlope = settings.maxSlope;
    m_params.layer = settings.layer;
    m_params.layerThreshold = settings.layerThreshold;
    m_params.minScale = settings.minScale;
    m_params.maxScale = settings.maxScale;
    m_params.minYaw = settings.minYaw;
    m_params.maxYaw = settings.maxYaw;
    m_params.orientation = settings.alignDownslope ? 2 : settings.alignToNormal ? 1 : 0;
    m_params.downslopeJitter = settings.downslopeJitter;
    m_params.embedDepth = settings.embedDepth;
    m_params.maxInstances = static_cast<int>(settings.maxInstances);
}

void TerrainScatterSection::DrawBakeSection(EditorContext& context, scene::GameObject* terrainObject, TerrainMapsSection& maps)
{
    if (!ImGui::CollapsingHeader(LOC("3. Trees / Rocks Placement"))) {
        return;
    }
    ImGui::PushID("Scatter");
    auto& scene = *context.activeScene;
    scene::GameObject* targetObject = scene.FindByGuid(m_scatterTargetId);
    const std::string preview = targetObject ? TerrainToolObjectLabel(*targetObject) : LOCT("Select placement object...");
    if (ImGui::BeginCombo(LOC("Placement Object"), preview.c_str())) {
        for (auto& object : scene.GameObjects()) {
            ImGui::PushID(object.instanceId.c_str());
            if (ImGui::Selectable(TerrainToolObjectLabel(object).c_str(), object.instanceId == m_scatterTargetId)) {
                m_scatterTargetId = object.instanceId;
                targetObject = &object;
                m_scatterStatus.clear();
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    auto* selected = context.GetSelectedGO();
    ImGui::BeginDisabled(selected == nullptr);
    if (ImGui::SmallButton(LOC("Use Selected Object"))) {
        targetObject = selected;
        m_scatterTargetId = selected->instanceId;
        m_scatterStatus.clear();
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("%s", LOCT("Model template (.terrainpaint / .meshinstances)"));
    TerrainToolPathField("##scatterSource", m_scatterSource, sizeof(m_scatterSource));
    if (targetObject) {
        const auto* instances = targetObject->GetComponent<scene::InstancedMeshComponent>();
        if (instances && !instances->m_instanceSetRef.path.empty()) {
            widgets::TextWrapped(LOCT("Current template: %s"), instances->m_instanceSetRef.path.c_str());
        }
    }
    widgets::TextWrapped("%s", LOCT("Choose a model template, or leave it blank to reuse this object's current template. Baking replaces this object's placements and supports Undo."));
    ImGui::DragFloat(LOC("Spacing [world m]"), &m_params.spacing, 0.1f, 0.25f, 10000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderFloat(LOC("Density"), &m_params.density, 0.0f, 1.0f);
    ImGui::TextDisabled("%s", LOCT("Placement density map (optional)"));
    TerrainToolPathField("##ScatterDensityMap", m_scatterDensityMap, sizeof(m_scatterDensityMap));
    ImGui::BeginDisabled(!terrainObject || !m_scatterDensityMap[0]);
    if (ImGui::Button(LOC("Preview density mask"))) {
        const auto* terrain = terrainObject->GetComponent<scene::TerrainComponent>();
        if (maps.ShowDensityMask(context.projectRoot, m_scatterDensityMap, terrain)) {
            m_scatterStatus = LOCT("OK: Density mask shown in Scene View");
        } else {
            m_scatterStatus = LOCT("Error: Could not read the placement density map");
        }
    }
    ImGui::EndDisabled();
    DrawSettings(terrainObject);
    ImGui::DragInt(LOC("Placements per 128 m Cell"), &m_params.maxPlacementsPerCell, 1.0f, 0, 1000000,
        "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("%s", LOCT("0 leaves the number of placements per cell unlimited."));
    auto args = MakeArguments(terrainObject ? terrainObject->instanceId : std::string{},
        targetObject ? targetObject->instanceId : std::string{});
    args.Set("maxPlacementsPerCell", m_params.maxPlacementsPerCell);
    args.Set("densityMap", std::string(m_scatterDensityMap));
    ImGui::BeginDisabled(!terrainObject || !targetObject || !CanInvokeOperator(context, "terrain.scatter", args));
    if (ImGui::Button(LOC("Bake Placements"), {-1.0f, 0.0f})) {
        m_scatterStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.scatter", args));
    }
    ImGui::EndDisabled();
    TerrainToolStatus(m_scatterStatus);
    ImGui::PopID();
}

void TerrainScatterSection::DrawSettings(scene::GameObject* terrainObject)
{
    ImGui::DragInt(LOC("Seed"), &m_params.seed, 1.0f, 0, (std::numeric_limits<int>::max)(), "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloatRange2(LOC("Height [world m]"), &m_params.minHeight, &m_params.maxHeight, 1.0f, -100000.0f, 100000.0f);
    ImGui::DragFloatRange2(LOC("Slope [deg]"), &m_params.minSlope, &m_params.maxSlope, 0.5f, 0.0f, 90.0f);
    const auto* terrain = terrainObject ? terrainObject->GetComponent<scene::TerrainComponent>() : nullptr;
    TerrainToolLayerCombo("Placement Layer", terrain, m_params.layer, true);
    if (m_params.layer >= 0) {
        ImGui::SliderFloat(LOC("Layer Threshold"), &m_params.layerThreshold, 0.0f, 1.0f);
    }
    ImGui::DragFloatRange2(LOC("Scale"), &m_params.minScale, &m_params.maxScale, 0.01f, 0.01f, 100.0f);
    static constexpr const char* ORIENTATIONS[] = {"Upright", "Surface Normal", "Downslope"};
    widgets::ItemCombo(LOC("Orientation"), &m_params.orientation, ORIENTATIONS, IM_ARRAYSIZE(ORIENTATIONS));
    if (m_params.orientation == 2) {
        ImGui::DragFloat(LOC("Downslope Jitter [deg]"), &m_params.downslopeJitter, 0.5f, 0.0f, 180.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::DragFloatRange2(LOC("Yaw [deg]"), &m_params.minYaw, &m_params.maxYaw, 1.0f, -360.0f, 360.0f);
    if (m_params.orientation == 2) {
        ImGui::SetItemTooltip("%s", LOCT("Yaw is used on nearly flat ground."));
    }
    ImGui::DragFloat(LOC("Embed Depth [world m]"), &m_params.embedDepth, 0.01f, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragInt(LOC("Instance Limit"), &m_params.maxInstances, 100.0f, 1, 1000000, "%d", ImGuiSliderFlags_AlwaysClamp);

}

OpArgs TerrainScatterSection::MakeArguments(const std::string& terrainId, const std::string& targetId) const
{
    OpArgs args;
    args.Set("terrain", terrainId);
    if (!targetId.empty()) {
        args.Set("target", targetId);
        if (m_scatterSource[0] != '\0') {
            args.Set("source", std::string(m_scatterSource));
        }
    }
    args.Set("spacing", m_params.spacing);
    args.Set("density", m_params.density);
    args.Set("seed", m_params.seed);
    args.Set("minHeight", m_params.minHeight);
    args.Set("maxHeight", m_params.maxHeight);
    args.Set("minSlope", m_params.minSlope);
    args.Set("maxSlope", m_params.maxSlope);
    args.Set("layer", m_params.layer);
    args.Set("layerThreshold", m_params.layerThreshold);
    args.Set("minScale", m_params.minScale);
    args.Set("maxScale", m_params.maxScale);
    args.Set("minYaw", m_params.minYaw);
    args.Set("maxYaw", m_params.maxYaw);
    args.Set("alignToNormal", m_params.orientation == 1);
    args.Set("alignDownslope", m_params.orientation == 2);
    args.Set("downslopeJitter", m_params.downslopeJitter);
    args.Set("embedDepth", m_params.embedDepth);
    args.Set("maxInstances", m_params.maxInstances);
    return args;
}

} // namespace fbzz::editor
