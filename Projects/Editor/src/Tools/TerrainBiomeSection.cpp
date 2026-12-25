/// @file    TerrainBiomeSection.cpp
/// @brief   標高・斜面による層の焼き込みとレイヤーマスク取り込みセクションの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainBiomeSection.hpp"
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

TerrainBiomeSection::TerrainBiomeSection(TerrainGrassSection& grass)
    : m_grass(grass)
{
}

void TerrainBiomeSection::ClearStatus()
{
    m_biomeStatus.clear();
    m_layerMaskStatus.clear();
}

void TerrainBiomeSection::Draw(EditorContext& context, scene::GameObject* target)
{
    const auto* terrain = target ? target->GetComponent<scene::TerrainComponent>() : nullptr;
    if (ImGui::CollapsingHeader(LOC("2. Grass / Rock / Snow"))) {
        ImGui::PushID("Biome");
        widgets::TextWrapped("%s", LOCT("Bake height and slope rules into editable terrain layers. Paint can refine the result, and grass can follow the grass layer."));
        TerrainToolLayerCombo("Grass Layer", terrain, m_grass.GrassLayer());
        TerrainToolLayerCombo("Rock Layer", terrain, m_biomeRockLayer);
        TerrainToolLayerCombo("Snow Layer", terrain, m_biomeSnowLayer);
        ImGui::DragFloat(LOC("Snow Height [world m]"), &m_biomeSnowHeight, 1.0f);
        ImGui::DragFloat(LOC("Snow Fade [m]"), &m_biomeSnowFade, 1.0f, 0.01f, 10000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SliderFloat(LOC("Rock Slope [deg]"), &m_biomeRockSlope, 0.0f, 90.0f);
        ImGui::SliderFloat(LOC("Slope Fade [deg]"), &m_biomeSlopeFade, 0.01f, 90.0f);
        if (terrain && terrain->LayerCount() < 3) {
            widgets::TextWrapped("%s", LOCT("Assign three terrain materials in the Inspector before baking."));
        }
        OpArgs args;
        args.Set("node", target ? target->instanceId : std::string{});
        args.Set("grassLayer", m_grass.GrassLayer());
        args.Set("rockLayer", m_biomeRockLayer);
        args.Set("snowLayer", m_biomeSnowLayer);
        args.Set("snowHeight", m_biomeSnowHeight);
        args.Set("snowFade", m_biomeSnowFade);
        args.Set("rockSlope", m_biomeRockSlope);
        args.Set("slopeFade", m_biomeSlopeFade);
        ImGui::BeginDisabled(!target || !CanInvokeOperator(context, "terrain.biome.bake", args));
        if (ImGui::Button(LOC("Bake Terrain Layers"), { -1.0f, 0.0f })) {
            m_biomeStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.biome.bake", args));
        }
        ImGui::EndDisabled();
        TerrainToolStatus(m_biomeStatus);
        m_grass.DrawSetupControls(context, target);
        ImGui::PopID();
    }
    if (ImGui::CollapsingHeader(LOC("Layer Mask PNG"))) {
        ImGui::PushID("LayerMask");
        widgets::TextWrapped("%s", LOCT("White paints the chosen layer; black keeps existing weights. Use a forest or meadow mask to control placement."));
        TerrainToolPathField("##maskPath", m_layerMaskPath, sizeof(m_layerMaskPath));
        TerrainToolLayerCombo("Layer", terrain, m_layerMaskLayer);
        ImGui::SliderFloat(LOC("Strength"), &m_layerMaskStrength, 0.0f, 1.0f);
        ImGui::Checkbox(LOC("Invert"), &m_layerMaskInvert);
        OpArgs args;
        args.Set("node", target ? target->instanceId : std::string{});
        args.Set("path", std::string(m_layerMaskPath));
        args.Set("layer", m_layerMaskLayer);
        args.Set("strength", m_layerMaskStrength);
        args.Set("invert", m_layerMaskInvert);
        ImGui::BeginDisabled(!target || m_layerMaskPath[0] == '\0'
            || !CanInvokeOperator(context, "terrain.layer.import_mask", args));
        if (ImGui::Button(LOC("Import Layer Mask"), { -1.0f, 0.0f })) {
            m_layerMaskStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.layer.import_mask", args));
        }
        ImGui::EndDisabled();
        TerrainToolStatus(m_layerMaskStatus);
        ImGui::PopID();
    }
}

} // namespace fbzz::editor
