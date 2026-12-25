/// @file    TerrainHeightStampPaint.cpp
/// @brief   高さ画像のスタンプブラシのパネル・貼り付け・プレビューの実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainHeightStampPaint.hpp"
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

TerrainHeightStampPaint::TerrainHeightStampPaint(TerrainToolState& state)
    : m_state(state)
{
}

void TerrainHeightStampPaint::DrawContent()
{
    ImGui::SeparatorText(LOC("HeightMap Stamp"));
    ImGui::TextDisabled("%s", LOCT("Image (PNG / TGA / DDS)"));
    TerrainToolPathField("##HeightStampPath", m_path, sizeof(m_path));
    widgets::TextWrapped("%s", LOCT("Drop a height image here, then click the selected terrain to paste once. The bright edge marks the top of the image."));
    ImGui::DragFloat(LOC("Width [m]"), &m_settings.width, 0.5f, 0.01f, 100000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(LOC("Depth [m]"), &m_settings.depth, 0.5f, 0.01f, 100000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SliderFloat(LOC("Rotation [deg]"), &m_settings.rotationDegrees, -180.0f, 180.0f, "%.1f");
    ImGui::DragFloat(LOC("Height [m]"), &m_settings.heightScale, 0.25f, -100000.0f, 100000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::DragFloat(LOC("Height Offset [m]"), &m_settings.heightOffset, 0.25f, -100000.0f, 100000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox(LOC("Black = Zero (off: gray = zero)"), &m_unipolar);
    constexpr const char* modes[] = {"Add height", "Replace", "Maximum", "Minimum"};
    int blend = static_cast<int>(m_settings.blend);
    if (widgets::ItemCombo(LOC("Blend"), &blend, modes, IM_ARRAYSIZE(modes))) {
        m_settings.blend = static_cast<TerrainHeightStampBlend>(blend);
    }
    if (m_settings.blend != TerrainHeightStampBlend::ADD) {
        ImGui::Checkbox(LOC("Anchor to Clicked Height"), &m_anchor);
    }
    ImGui::SliderFloat(LOC("Stamp Strength"), &m_settings.strength, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat(LOC("Edge Fade"), &m_settings.edgeFade, 0.0f, 0.5f, "%.2f");
    widgets::TextWrapped("%s", LOCT("Dimensions and height follow the terrain's axes and scale. The inner outline marks where the edge fade ends."));
    ImGui::TextDisabled("%s", LOCT("[ / ] : Size    Shift+[ / ] : Strength"));
    TerrainToolStatus(m_status);
}

void TerrainHeightStampPaint::StepByKeys(const TerrainStepKeys& keys)
{
    const bool decrease = keys.decrease;
    const bool increase = keys.increase;
    const bool shift = keys.shift;
    const float factor = decrease ? 0.9f : increase ? 1.1f : 1.0f;
    if (shift) {
        m_settings.strength = std::clamp(m_settings.strength + (factor - 1.0f) * 0.2f, 0.0f, 1.0f);
    } else {
        m_settings.width = std::clamp(m_settings.width * factor, 0.01f, 100000.0f);
        m_settings.depth = std::clamp(m_settings.depth * factor, 0.01f, 100000.0f);
    }
}

void TerrainHeightStampPaint::PasteAtHit(EditorContext& context, bool pressed)
{
    if (!pressed || !m_state.isHovering || !m_state.hitTerrain || m_state.hitTerrain->instanceId != m_state.targetTerrainId) {
        return;
    }
    OpArgs args;
    args.Set("node", m_state.hitTerrain->instanceId);
    args.Set("path", std::string(m_path));
    args.Set("center", m_state.hitPoint);
    args.Set("width", m_settings.width);
    args.Set("depth", m_settings.depth);
    args.Set("rotation", m_settings.rotationDegrees);
    args.Set("heightScale", m_settings.heightScale);
    float offset = m_settings.heightOffset;
    if (m_anchor && m_settings.blend != TerrainHeightStampBlend::ADD) {
        offset += ToTerrainLocal(m_state.hitTerrain->transform, m_state.hitPoint).y;
    }
    args.Set("heightOffset", offset);
    args.Set("strength", m_settings.strength);
    args.Set("edgeFade", m_settings.edgeFade);
    args.Set("unipolar", m_unipolar);
    constexpr const char* modes[] = {"add", "replace", "max", "min"};
    args.Set("blend", std::string(modes[static_cast<int>(m_settings.blend)]));
    m_status = TerrainToolOpStatus(InvokeOperator(context, "terrain.heightmap.stamp", args));
}

void TerrainHeightStampPaint::DrawPreview(const ImVec2& viewportMin, const ImVec2& viewportSize,
    const renderer::Camera& camera) const
{
    if (!m_state.hitTerrain || m_path[0] == '\0') {
        return;
    }
    const auto* terrain = m_state.hitTerrain->GetComponent<scene::TerrainComponent>();
    if (!terrain) {
        return;
    }
    auto settings = m_settings;
    settings.centerLocal = ToTerrainLocal(m_state.hitTerrain->transform, m_state.hitPoint);
    if (!IsValidTerrainHeightStamp(*terrain, settings)) {
        return;
    }
    const float angle = std::remainder(settings.rotationDegrees, 360.0f) * (math::PI / 180.0f);
    const float cosine = std::cos(angle), sine = std::sin(angle);
    const auto viewProjection = camera.GetViewProjection();
    auto* draw = ImGui::GetForegroundDrawList();
    draw->PushClipRect(viewportMin, {viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y}, true);
    const auto point = [&](float u, float v) {
        const float x = (u - 0.5f) * settings.width, z = (v - 0.5f) * settings.depth;
        math::Vector3 local{settings.centerLocal.x + cosine * x + sine * z, 0.0f,
            settings.centerLocal.z - sine * x + cosine * z};
        local.y = terrain->GetHeightAt(local.x, local.z);
        return local;
    };
    const auto inside = [&](const math::Vector3& local) {
        return local.x >= 0.0f && local.x <= (terrain->columns - 1) * terrain->cellSize
            && local.z >= 0.0f && local.z <= (terrain->rows - 1) * terrain->cellSize;
    };
    const auto outline = [&](float margin, bool inner) {
        const float corners[][2] = {{margin, margin}, {1.0f - margin, margin},
            {1.0f - margin, 1.0f - margin}, {margin, 1.0f - margin}};
        for (int side = 0; side < 4; ++side) {
            const auto& a = corners[side];
            const auto& b = corners[(side + 1) % 4];
            auto previous = point(a[0], a[1]);
            for (int segment = 1; segment <= 32; ++segment) {
                const float t = static_cast<float>(segment) / 32.0f;
                const auto current = point(std::lerp(a[0], b[0], t), std::lerp(a[1], b[1], t));
                if (inside(previous) && inside(current)) {
                    const auto from = TerrainToolProject(viewProjection, viewportMin, viewportSize, ToTerrainWorld(m_state.hitTerrain->transform, previous));
                    const auto to = TerrainToolProject(viewProjection, viewportMin, viewportSize, ToTerrainWorld(m_state.hitTerrain->transform, current));
                    const ImU32 color = inner ? IM_COL32(96, 200, 255, 120)
                        : side == 0 ? IM_COL32(240, 225, 100, 255) : IM_COL32(96, 200, 255, 240);
                    draw->AddLine(from, to, color, inner ? 1.0f : 2.0f);
                }
                previous = current;
            }
        }
    };
    outline(0.0f, false);
    if (settings.edgeFade > 0.0f && settings.edgeFade < 0.5f) {
        outline(settings.edgeFade, true);
    }
    draw->AddCircle(TerrainToolProject(viewProjection, viewportMin, viewportSize, m_state.hitPoint), 4.0f, IM_COL32(240, 225, 100, 255));
    draw->PopClipRect();
}

} // namespace fbzz::editor
