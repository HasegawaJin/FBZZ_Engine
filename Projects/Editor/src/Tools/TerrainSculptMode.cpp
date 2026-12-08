/// @file    TerrainSculptMode.cpp
/// @brief   地形の高さ彫刻 (Sculpt / Ramp) のブラシ適用とパネル表示の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @see Docs/design/terrain-layers.md
#include "TerrainSculptMode.hpp"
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

TerrainSculptMode::TerrainSculptMode(TerrainToolState& state)
    : m_state(state)
{
}

const char* TerrainSculptMode::Label(TerrainSculptOp op)
{
    switch (op) {
        case TerrainSculptOp::Raise:            return "Raise";
        case TerrainSculptOp::Lower:            return "Lower";
        case TerrainSculptOp::Smooth:           return "Smooth";
        case TerrainSculptOp::Flatten:          return "Flatten";
        case TerrainSculptOp::Stamp:            return "Stamp";
        case TerrainSculptOp::Noise:            return "Noise";
        case TerrainSculptOp::ThermalErosion:   return "Thermal";
        case TerrainSculptOp::HydraulicErosion: return "Hydraulic";
        case TerrainSculptOp::Terrace:          return "Terrace";
    }
    return "?";
}

int TerrainSculptMode::RampSampleCount(float lengthWorld, float radius)
{
    return std::clamp(static_cast<int>(lengthWorld / std::max(radius, 0.5f)) + 2, 3, 256);
}

void TerrainSculptMode::SelectOp(TerrainSculptOp op)
{
    m_selected = op;
    m_ramp = false;
}

std::string TerrainSculptMode::StatusLabel() const
{
    return m_ramp ? "Ramp" : Label(m_selected);
}

void TerrainSculptMode::DrawContent()
{
    ImGui::TextDisabled("Brush Mode");
    const float rightEdge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    constexpr int kSculptModeCount = static_cast<int>(TerrainSculptOp::Terrace) + 1;
    for (int i = 0; i < kSculptModeCount; ++i) {
        const auto mode = static_cast<TerrainSculptOp>(i);
        if (TerrainToolFlowButton(Label(mode), !m_ramp && m_selected == mode, rightEdge, i == 0,
                                  ThemeColor::Success)) {
            SelectOp(mode);
        }
    }
    if (TerrainToolFlowButton("Ramp", m_ramp, rightEdge, false, ThemeColor::Success)) {
        m_ramp = true;
    }

    ImGui::Spacing();
    if (m_ramp) {
        ImGui::TextWrapped("Click to set the start, drag to the end, release to build the ramp. "
                           "Strength 1 matches the slope exactly.");
        return;
    }
    switch (m_selected) {
        case TerrainSculptOp::Noise:
            ImGui::SliderFloat("Noise Scale [m]", &m_state.brush.noiseScale, 0.5f, 200.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderInt("Octaves", &m_state.brush.noiseOctaves, 1, 8);
            ImGui::InputScalar("Seed", ImGuiDataType_U32, &m_state.brush.seed);
            ImGui::SameLine();
            if (ImGui::SmallButton("Next")) {
                ++m_state.brush.seed;
            }
            break;
        case TerrainSculptOp::ThermalErosion:
            ImGui::SliderFloat("Talus [deg]", &m_state.brush.talusDegrees, 5.0f, 85.0f, "%.0f");
            ImGui::TextDisabled("Slopes steeper than the talus angle crumble.");
            break;
        case TerrainSculptOp::HydraulicErosion:
            ImGui::SliderInt("Droplets", &m_state.brush.erosionDroplets, 1, 512);
            ImGui::InputScalar("Seed", ImGuiDataType_U32, &m_state.brush.seed);
            break;
        case TerrainSculptOp::Terrace:
            ImGui::SliderFloat("Step [m]", &m_state.brush.terraceStep, 0.1f, 50.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
            ImGui::SliderFloat("Sharpness", &m_state.brush.terraceSharpness, 0.0f, 1.0f, "%.2f");
            break;
        default:
            ImGui::TextDisabled("Shift+drag: Smooth   Ctrl+drag: Lower");
            break;
    }
}

void TerrainSculptMode::UpdateModifierOverride(bool viewportHovered)
{
    // 修飾キーによる一時上書き (Unity Terrain 互換)。Ctrl を優先し、Ctrl+Shift は Lower。Ramp 中は上書きしない。
    const ImGuiIO& io = ImGui::GetIO();
    m_effective = m_selected;
    if (m_state.mode == TerrainToolMode::Sculpt && !m_ramp && viewportHovered) {
        if (io.KeyCtrl) {
            m_effective = TerrainSculptOp::Lower;
        } else if (io.KeyShift) {
            m_effective = TerrainSculptOp::Smooth;
        }
    }
}

bool TerrainSculptMode::ApplyDab(const TerrainDabInput& input)
{
    // Flatten は最初のクリックで基準高さを固定する。
    if (m_effective == TerrainSculptOp::Flatten && !m_flattenLocked) {
        m_flattenTarget = input.hitTerrain.GetHeightAt(input.hitLocal.x, input.hitLocal.z);
        m_flattenLocked = true;
    }

    // ブラシ範囲に重なる全 Terrain を編集する。カーソル下の 1 つだけだと境界に段差・継ぎ目が残る。
    // 共有境界の頂点は同一のワールド点なので、各 Terrain のローカルへブラシ中心を変換すれば同じデルタが入る。
    // colliderDirty は確定時に 1 回だけ立てる (毎フレーム BVH 再構築を避ける)。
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
        const auto edited = ApplyTerrainSculpt(*tc, localN, input.brush, m_effective, m_flattenTarget, input.dt, input.stroke.Step());
        snapshot.Include(edited, TerrainStrokeRecorder::Channel::HEIGHT);
        tc->RequestHeightPreview(edited);
        changed |= !edited.Empty();
    }
    return changed;
}

void TerrainSculptMode::EndStroke()
{
    m_flattenLocked = false;
}

void TerrainSculptMode::ResetStroke()
{
    m_rampDragging = false;
    m_flattenLocked = false;
}

void TerrainSculptMode::UpdateRamp(EditorContext& context, TerrainStrokeRecorder& stroke, bool mousePressed, bool mouseReleased)
{
    auto& scene = *context.activeScene;
    const auto& markDirty = context.markSceneDirty;
    if (mousePressed && m_state.isHovering && !m_rampDragging) {
        m_rampDragging   = true;
        m_rampStartWorld = m_state.hitPoint;
        m_rampEndWorld   = m_state.hitPoint;
    }
    if (m_rampDragging && m_state.isHovering) {
        m_rampEndWorld = m_state.hitPoint;
    }
    if (!m_rampDragging || !mouseReleased) {
        return;
    }

    m_rampDragging = false;
    stroke.ClearSnapshots();

    // 線分全体を半径刻みで標本化して重なりを判定する。両端と中点だけだと、長い坂が途中で横切る Terrain を取りこぼす。
    const float dxW = m_rampEndWorld.x - m_rampStartWorld.x;
    const float dzW = m_rampEndWorld.z - m_rampStartWorld.z;
    const float lengthW = std::sqrt(dxW * dxW + dzW * dzW);
    const int samples = RampSampleCount(lengthW, m_state.brush.radius);

    bool any = false;
    for (scene::EntityID eid : scene.GetEntities<scene::TerrainComponent>()) {
        auto* go = scene.GetGameObject(eid);
        auto* tc = scene.GetComponent<scene::TerrainComponent>(eid);
        if (!go || !tc || !tc->enabled || tc->heightData.empty()) {
            continue;
        }
        const math::Vector3 startLocal = ToTerrainLocal(go->transform, m_rampStartWorld);
        const math::Vector3 endLocal   = ToTerrainLocal(go->transform, m_rampEndWorld);
        bool overlaps = false;
        for (int i = 0; i < samples && !overlaps; ++i) {
            const float t = static_cast<float>(i) / static_cast<float>(samples - 1);
            const math::Vector3 p{
                math::Lerp(startLocal.x, endLocal.x, t), 0.0f, math::Lerp(startLocal.z, endLocal.z, t) };
            overlaps = BrushOverlapsTerrainXZ(*tc, p, m_state.brush.radius);
        }
        if (!overlaps) {
            continue;
        }
        auto& snapshot = stroke.CaptureBefore(*go, *tc);
        const auto edited = ApplyTerrainRamp(*tc, startLocal, endLocal, m_state.brush);
        snapshot.Include(edited, TerrainStrokeRecorder::Channel::HEIGHT);
        tc->RequestHeightPreview(edited);
        any |= !edited.Empty();
    }
    if (any && markDirty) {
        markDirty();
    }
    stroke.Commit(context, "Ramp Terrain", true);
}

void TerrainSculptMode::DrawRampPreview(
    const ImVec2&           viewportMin,
    const ImVec2&           viewportSize,
    const renderer::Camera& camera) const
{
    const math::Matrix4 vp = camera.GetViewProjection();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    constexpr ImU32 kCenter = IM_COL32(255, 160, 40, 240);
    constexpr ImU32 kEdge   = IM_COL32(255, 160, 40, 120);

    const math::Vector3& a = m_rampStartWorld;
    const math::Vector3& b = m_rampEndWorld;
    const float dx = b.x - a.x;
    const float dz = b.z - a.z;
    const float len = std::sqrt(dx * dx + dz * dz);
    // 坂の幅 (radius) を線分に垂直な 2 本で示す。長さ 0 のあいだは向きが無いので中心線だけ描く。
    const float px = len > 1e-4f ? -dz / len * m_state.brush.radius : 0.0f;
    const float pz = len > 1e-4f ?  dx / len * m_state.brush.radius : 0.0f;

    auto project = [&](const math::Vector3& p) { return TerrainToolProject(vp, viewportMin, viewportSize, p); };
    dl->AddLine(project(a), project(b), kCenter, 2.5f);
    if (len > 1e-4f) {
        dl->AddLine(project({ a.x + px, a.y, a.z + pz }), project({ b.x + px, b.y, b.z + pz }), kEdge, 1.5f);
        dl->AddLine(project({ a.x - px, a.y, a.z - pz }), project({ b.x - px, b.y, b.z - pz }), kEdge, 1.5f);
    }
    dl->AddCircleFilled(project(a), 5.0f, kCenter);
    dl->AddCircle(project(b), 6.0f, kCenter, 0, 2.0f);
}

} // namespace fbzz::editor
