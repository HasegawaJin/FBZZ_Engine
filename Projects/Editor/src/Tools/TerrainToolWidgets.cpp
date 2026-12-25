/// @file    TerrainToolWidgets.cpp
/// @brief   地形ツールの各部品が共有する ImGui 部品・投影・ブラシ円の描画の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainToolWidgets.hpp"
#include "TerrainAuthoring.hpp"
#include "TerrainHistory.hpp"
#include "TerrainScatter.hpp"
#include "WorldAuthoring.hpp"
#include "TerrainBrush.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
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

bool IsTerrainPaintReference(const std::string& reference)
{
    return asset::ClassifyAssetPath(asset::AssetManager::ResolveAssetPath(reference)) == asset::AssetKind::TerrainPaint;
}

ImU32 TerrainPaintColor(size_t index)
{
    constexpr ImU32 COLORS[] = {
        IM_COL32(97, 220, 162, 255), IM_COL32(251, 174, 97, 255), IM_COL32(102, 195, 249, 255),
        IM_COL32(235, 126, 186, 255), IM_COL32(217, 210, 104, 255), IM_COL32(172, 145, 254, 255),
        IM_COL32(251, 117, 103, 255), IM_COL32(97, 220, 218, 255), IM_COL32(195, 235, 129, 255),
        IM_COL32(240, 160, 218, 255), IM_COL32(152, 166, 245, 255), IM_COL32(245, 202, 139, 255),
        IM_COL32(98, 184, 144, 255), IM_COL32(242, 232, 204, 255), IM_COL32(104, 161, 220, 255),
        IM_COL32(223, 158, 132, 255)
    };
    static_assert(std::size(COLORS) == TERRAIN_SCATTER_PALETTE_LIMIT);
    return COLORS[index % std::size(COLORS)];
}

std::string TerrainToolObjectLabel(const scene::GameObject& object)
{
    return object.name + " [" + object.instanceId.substr(0, 8) + "]";
}

void TerrainToolPathField(const char* id, char* path, size_t capacity)
{
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputText(id, path, capacity);
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            strncpy_s(path, capacity, static_cast<const char*>(payload->Data), _TRUNCATE);
        }
        ImGui::EndDragDropTarget();
    }
}

void TerrainToolStatus(const std::string& status)
{
    if (status.empty()) {
        return;
    }
    const bool ok = status.starts_with("OK");
    ImGui::PushStyleColor(ImGuiCol_Text, ok ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f) : ImVec4(1.0f, 0.4f, 0.4f, 1.0f));
    widgets::TextWrapped("%s", loc::RuntimeText(status.c_str()));
    ImGui::PopStyleColor();
}

std::string TerrainToolOpStatus(const OpResult& result)
{
    return (result.ok ? "OK: " : LOCT("Error: ")) + OperatorStatusText(result);
}

void TerrainToolLayerCombo(const char* label, const scene::TerrainComponent* terrain, int& layer, bool allowAll,
    const char* unsetLabel)
{
    std::string preview = layer < 0 ? std::string(LOCT(unsetLabel)) : LOCT("Layer ") + std::to_string(layer);
    if (terrain && layer >= 0 && layer < terrain->LayerCount()) {
        preview += "  " + terrain->layerMaterials[static_cast<size_t>(layer)];
    }
    if (!ImGui::BeginCombo(LOC(label), preview.c_str())) {
        return;
    }
    if (allowAll && ImGui::Selectable(unsetLabel, layer < 0)) {
        layer = -1;
    }
    if (terrain) {
        for (int i = 0; i < terrain->LayerCount(); ++i) {
            const std::string name = "Layer " + std::to_string(i) + "  " + terrain->layerMaterials[static_cast<size_t>(i)];
            if (ImGui::Selectable(name.c_str(), layer == i)) {
                layer = i;
            }
        }
    }
    ImGui::EndCombo();
}

const char* TerrainToolLayerDisplayName(const std::string& path)
{
    if (path.empty()) {
        return "(empty)";
    }

    const size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path.c_str() : path.c_str() + slash + 1;
}

/// @return シーン内の最初の有効な地形。無ければ null。
scene::TerrainComponent* TerrainToolFirstTerrain(scene::Scene& scene, scene::GameObject** outObject)
{
    for (scene::EntityID eid : scene.GetEntities<scene::TerrainComponent>()) {
        auto* tc = scene.GetComponent<scene::TerrainComponent>(eid);
        if (tc && tc->enabled) {
            if (outObject) {
                *outObject = scene.GetGameObject(eid);
            }
            return tc;
        }
    }
    return nullptr;
}

/// @brief ワールド座標をビューポートのスクリーン座標へ投影する。カメラの後ろは画面外の値を返す。
ImVec2 TerrainToolProject(const math::Matrix4& viewProjection, const ImVec2& viewportMin,
                          const ImVec2& viewportSize, const math::Vector3& p)
{
    const math::Vector4 clip = viewProjection * math::Vector4{ p.x, p.y, p.z, 1.0f };
    if (clip.w < 0.001f) {
        return { -99999.0f, -99999.0f };
    }
    const float ndcX = clip.x / clip.w;
    const float ndcY = clip.y / clip.w;
    return {
        viewportMin.x + (ndcX + 1.0f) * 0.5f * viewportSize.x,
        viewportMin.y + (1.0f - (ndcY + 1.0f) * 0.5f) * viewportSize.y
    };
}

/// @brief 横幅に収まる限り同じ行へ並べる SmallButton。
/// @return 押されたか。
bool TerrainToolFlowButton(const char* label, bool active, float rightEdge, bool first, ThemeColor activeColor)
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float width = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f;
    if (!first && ImGui::GetItemRectMax().x + style.ItemSpacing.x + width < rightEdge) {
        ImGui::SameLine();
    }
    if (active) {
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(activeColor));
    }
    const bool pressed = ImGui::SmallButton(label);
    if (active) {
        ImGui::PopStyleColor();
    }
    return pressed;
}


void DrawTerrainBrushRing(const TerrainBrushRing& ring, const ImVec2& viewportMin, const ImVec2& viewportSize,
    const renderer::Camera& camera)
{
    // リングは地形ローカル XZ で分割し各点の地表高を引く。中心の高さの水平円だと斜面で編集範囲から浮いて見える。
    // GetForegroundDrawList を使う。GetWindowDrawList だとビューポート画像の裏に隠れうる。
    if (!ring.terrain) {
        return;
    }

    const auto* terrain = ring.terrain->GetComponent<scene::TerrainComponent>();
    if (!terrain || terrain->heightData.empty()) {
        return;
    }

    FBZZ_PROFILE_SCOPE("TerrainTool::DrawBrushPreview");
    const math::Matrix4 vp = camera.GetViewProjection();
    const math::Matrix4 world = ring.terrain->transform.GetWorldMatrix();
    ImDrawList* dl = ImGui::GetForegroundDrawList();

    // 半径は地形のスケール適用後の距離で指定される場合があるため、ローカルへ戻して楕円の半径にする。
    const auto worldScale = ring.terrain->transform.worldScale;
    const float radiusX = ring.compensateScale ? ring.radius / std::max(std::abs(worldScale.x), 0.00001f) : ring.radius;
    const float radiusZ = ring.compensateScale ? ring.radius / std::max(std::abs(worldScale.z), 0.00001f) : ring.radius;
    constexpr int kSegments = 64;

    const math::Vector3 hitLocal = ToTerrainLocal(ring.terrain->transform, ring.centerWorld);
    auto ringPoint = [&](float angle) {
        math::Vector3 localPoint = {
            hitLocal.x + std::cos(angle) * radiusX,
            0.0f,
            hitLocal.z + std::sin(angle) * radiusZ
        };
        localPoint.y = terrain->GetHeightAt(localPoint.x, localPoint.z);
        const auto point = world * math::Vector4{localPoint.x, localPoint.y, localPoint.z, 1.0f};
        return math::Vector3{point.x, point.y, point.z};
    };

    dl->PushClipRect(viewportMin, {viewportMin.x + viewportSize.x, viewportMin.y + viewportSize.y}, true);
    ImVec2 prev = TerrainToolProject(vp, viewportMin, viewportSize, ringPoint(0.0f));
    for (int i = 1; i <= kSegments; ++i) {
        const float angle = static_cast<float>(i) / static_cast<float>(kSegments) * math::TWO_PI;
        const ImVec2 cur = TerrainToolProject(vp, viewportMin, viewportSize, ringPoint(angle));
        dl->AddLine(prev, cur, ring.color, 1.5f);
        prev = cur;
    }
    if (!ring.label.empty()) {
        // ラベルはカーソルの右下へ置き、ビューポートの外へはみ出さないよう寄せる。
        const auto mouse = ImGui::GetMousePos();
        const auto size = ImGui::CalcTextSize(ring.label.c_str());
        const ImVec2 labelMin{
            std::max(viewportMin.x + 4.0f, std::min(mouse.x + 16.0f, viewportMin.x + viewportSize.x - size.x - 18.0f)),
            std::max(viewportMin.y + 4.0f, std::min(mouse.y + 16.0f, viewportMin.y + viewportSize.y - size.y - 14.0f))};
        const ImVec2 labelMax{labelMin.x + size.x + 12.0f, labelMin.y + size.y + 8.0f};
        dl->AddRectFilled(labelMin, labelMax, IM_COL32(20, 23, 25, 235), 4.0f);
        dl->AddText({labelMin.x + 6.0f, labelMin.y + 4.0f}, ring.color, ring.label.c_str());
    }
    dl->PopClipRect();
}

} // namespace fbzz::editor
