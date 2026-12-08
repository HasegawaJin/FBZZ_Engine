/// @file    TerrainHeightMapSection.cpp
/// @brief   高さ画像の取り込み・書き出しセクションの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHeightMapSection.hpp"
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
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/VFX/FiberComponent.hpp>
#include <Engine/Scene/Components/Geometry/InstancedMeshComponent.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Terrain/TerrainPaintAsset.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/FileSystem.hpp>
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

void TerrainHeightMapSection::ClearStatus()
{
    m_heightMapStatus.clear();
    m_heightMapExportStatus.clear();
}

void TerrainHeightMapSection::Draw(EditorContext& context, scene::GameObject* targetObject)
{
    if (!ImGui::CollapsingHeader("1. HeightMap Import / Export")) {
        return;
    }
    scene::TerrainComponent* target = targetObject
        ? targetObject->GetComponent<scene::TerrainComponent>() : nullptr;

    ImGui::TextDisabled("File Path (PNG / TGA / DDS)");
    TerrainToolPathField("##hmpath", m_heightMapPath, sizeof(m_heightMapPath));
    ImGui::TextDisabled("Drop an image from the Asset Browser.");
    OpArgs starter;
    starter.Set("node", targetObject ? targetObject->instanceId : std::string{});
    if (m_heightMapPath[0] != '\0') {
        starter.Set("path", std::string(m_heightMapPath));
    }
    ImGui::BeginDisabled(!targetObject || !CanInvokeOperator(context, "terrain.alpine.setup", starter));
    if (ImGui::Button("Alpine Starter (replace terrain)", { -1.0f, 0.0f })) {
        m_heightMapStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.alpine.setup", starter));
    }
    ImGui::EndDisabled();
    ImGui::TextWrapped("Starter: 513 x 513, 4 m cells, 640 m height and grass / rock / snow materials. An empty path uses AlpineRange_Height16.png. Undo restores the terrain.");
    ImGui::RadioButton("Unipolar  [0 → maxH]",    &m_heightMapUnipolar, 1);
    ImGui::RadioButton("Bipolar [-maxH → +maxH]", &m_heightMapUnipolar, 0);
    ImGui::Checkbox("Set terrain size on import", &m_heightMapResize);
    if (m_heightMapResize) {
        ImGui::DragInt("Columns", &m_heightMapColumns, 1.0f, 2, 4097, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragInt("Rows", &m_heightMapRows, 1.0f, 2, 4097, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Cell Size [m]", &m_heightMapCellSize, 0.1f, 0.01f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::DragFloat("Max Height [m]", &m_heightMapMaxHeight, 1.0f, 0.5f, 10000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    }
    ImGui::TextWrapped("The image is resampled to the terrain resolution. Import replaces heights; Undo restores them.");
    ImGui::Spacing();

    OpArgs args;
    args.Set("node", targetObject ? targetObject->instanceId : std::string{});
    args.Set("path", std::string(m_heightMapPath));
    args.Set("unipolar", m_heightMapUnipolar != 0);
    if (m_heightMapResize) {
        args.Set("columns", m_heightMapColumns);
        args.Set("rows", m_heightMapRows);
        args.Set("cellSize", m_heightMapCellSize);
        args.Set("maxHeight", m_heightMapMaxHeight);
    }
    const bool canImport = target && m_heightMapPath[0] != '\0' && CanInvokeOperator(context, "terrain.heightmap.import", args);
    if (!canImport) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Import into Terrain", { -1.0f, 0.0f })) {
        m_heightMapStatus = TerrainToolOpStatus(InvokeOperator(context, "terrain.heightmap.import", args));
    }
    if (!canImport) {
        ImGui::EndDisabled();
    }
    TerrainToolStatus(m_heightMapStatus);

    ImGui::Spacing();
    ImGui::TextDisabled("Export Path (16-bit PNG)");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText("##hmexport", m_heightMapExport, sizeof(m_heightMapExport));
    const bool canExport = target && m_heightMapExport[0] != '\0';
    if (!canExport) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Button("Export Heightmap", { -1.0f, 0.0f })) {
        std::string path = m_heightMapExport;
        // 出力は常に PNG なので、拡張子が違えば付け足す (WIC は拡張子で形式を決めないが、読み戻す側が拡張子を見る)。
        if (!(path.ends_with(".png") || path.ends_with(".PNG"))) {
            path += ".png";
        }
        if (!target) {
            m_heightMapExportStatus = "Error: Select a terrain";
        } else if (scene::SaveHeightMapToFile(path, *target, m_heightMapUnipolar != 0)) {
            m_heightMapExportStatus = "OK: " + path;
        } else {
            m_heightMapExportStatus = "Error: Save failed";
        }
    }
    if (!canExport) {
        ImGui::EndDisabled();
    }
    TerrainToolStatus(m_heightMapExportStatus);
}

} // namespace fbzz::editor
