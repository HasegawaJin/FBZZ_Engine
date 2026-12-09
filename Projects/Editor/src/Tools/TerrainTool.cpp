/// @file    TerrainTool.cpp
/// @brief   TerrainTool の実装: 部品の組み立て、毎フレームの入力処理、モード切替、ツールウィンドウ。
/// @author  Hasegawa Jin
/// @date    2026-05-31
/// @see Docs/design/terrain-layers.md
#include "TerrainTool.hpp"
#include "TerrainBiomeSection.hpp"
#include "TerrainFlowSection.hpp"
#include "TerrainGrassSection.hpp"
#include "TerrainHeightMapSection.hpp"
#include "TerrainHeightStampPaint.hpp"
#include "TerrainHoleMode.hpp"
#include "TerrainInstanceEditor.hpp"
#include "TerrainInstancePaint.hpp"
#include "TerrainMapsSection.hpp"
#include "TerrainPaintMode.hpp"
#include "TerrainRaycast.hpp"
#include "TerrainRecipeSection.hpp"
#include "TerrainScatterSection.hpp"
#include "TerrainSculptMode.hpp"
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

namespace {

/// @return 確定するストロークの Undo 履歴に出す名前。
const char* TerrainToolStrokeLabel(const TerrainToolState& state)
{
    switch (state.mode) {
    case TerrainToolMode::Sculpt:
        return "Sculpt Terrain";
    case TerrainToolMode::Paint:
        return state.IsGrassPaint() ? "Paint Terrain Grass" : "Paint Terrain";
    case TerrainToolMode::Hole:
        return "Edit Terrain Holes";
    }
    return "Edit Terrain";
}

} // namespace

TerrainTool::TerrainTool()
    : m_grass(std::make_unique<TerrainGrassSection>())
    , m_sculpt(std::make_unique<TerrainSculptMode>(m_state))
    , m_paint(std::make_unique<TerrainPaintMode>(m_state))
    , m_hole(std::make_unique<TerrainHoleMode>(m_state))
    , m_stamp(std::make_unique<TerrainHeightStampPaint>(m_state))
    , m_heightMap(std::make_unique<TerrainHeightMapSection>())
    , m_biome(std::make_unique<TerrainBiomeSection>(*m_grass))
    , m_maps(std::make_unique<TerrainMapsSection>(m_state))
    , m_flow(std::make_unique<TerrainFlowSection>())
    , m_recipe(std::make_unique<TerrainRecipeSection>())
    , m_scatter(std::make_unique<TerrainScatterSection>())
    , m_instances(std::make_unique<TerrainInstancePaint>(m_state, *m_scatter))
{
}

TerrainTool::~TerrainTool() = default;

TerrainTool::SculptMode TerrainTool::GetSculptMode() const
{
    return m_sculpt->SelectedOp();
}

void TerrainTool::SetSculptMode(SculptMode s)
{
    m_sculpt->SelectOp(s);
}

uint32_t TerrainTool::GetPaintLayer() const
{
    return m_paint->Layer();
}

void TerrainTool::SetPaintLayer(uint32_t layer)
{
    m_paint->SetLayer(layer);
}

TerrainInstancePaint& TerrainTool::InstancePaint()
{
    return *m_instances;
}

std::string TerrainTool::StatusLabel() const
{
    switch (m_state.mode) {
    case Mode::Sculpt:
        return m_sculpt->StatusLabel();
    case Mode::Paint:
        return m_paint->StatusLabel();
    case Mode::Hole:
        return m_hole->StatusLabel();
    }
    return {};
}

bool TerrainTool::SelectPaintInstance(EditorContext& context, const std::string& ownerId, uint32_t id)
{
    auto& editor = m_instances->Editor();
    if (!editor.IsSelectable(context, ownerId, id)) {
        return false;
    }
    SyncScene(*context.activeScene);
    editor.BeginSelection(context, ownerId, id);
    return true;
}

void TerrainTool::SyncScene(scene::Scene& scene)
{
    if (!m_stroke.SyncSceneGeneration(scene.GetRenderSceneGeneration())) {
        return;
    }

    // 別のシーンへ切り替わった。進行中のストローク・ドラッグ・選択・プレビューは古いシーンのものなので捨てる。
    m_instances->ResetForScene();
    m_sculpt->ResetStroke();
    m_state.hitTerrain = nullptr;
    m_flow->ClearPreview();
}

void TerrainTool::ClearAuthoringStatus()
{
    m_heightMap->ClearStatus();
    m_stamp->ClearStatus();
    m_biome->ClearStatus();
    m_grass->ClearStatus();
    m_maps->ClearStatus();
    m_flow->ClearStatus();
    m_scatter->ClearStatus();
}

void TerrainTool::Update(
    EditorContext&              context,
    const renderer::Camera&     camera,
    float                       dt,
    bool                        viewportHovered,
    const ImVec2&               viewportMin,
    const ImVec2&               viewportSize)
{
    if (!context.activeScene) {
        return;
    }
    auto& scene = *context.activeScene;
    const auto& markDirty = context.markSceneDirty;
    SyncScene(scene);

    // Scene View への重ね描き (流路・マップ) は、ツールが無効でもマップの重ね描きだけ出す。
    m_flow->ClearPreviewIfStale(context);
    m_maps->DrawOverlay(context, camera, viewportMin, viewportSize, m_scatter->DensityMapPath());
    if (m_state.active) {
        m_flow->DrawPreview(camera, viewportMin, viewportSize);
    }

    // ビューポート外・非アクティブではレイキャストしない。ただし進行中のストロークは離すまで追う。
    const bool scatterPaint = m_state.IsInstancePaint();
    const bool heightStamp = m_state.IsHeightStampPaint();
    if (!scatterPaint || !m_state.active) {
        m_instances->Deactivate();
    }
    if (m_state.active && scatterPaint && m_instances->IsSelecting()) {
        m_instances->Editor().UpdateSelection(context, camera, viewportMin, viewportSize, viewportHovered);
        return;
    }
    if (!m_state.active || !viewportHovered) {
        m_state.isHovering = false;
        m_state.hitTerrain = nullptr;
        const bool livePreview = scatterPaint && m_instances->HasLivePreview();
        if (!m_stroke.IsActive() && !m_sculpt->IsRampDragging() && !m_instances->HasStroke() && !livePreview) {
            return;
        }
    }

    // [ / ] で半径、Shift+[ / ] で強度。ホイールはカメラ操作と競合するため使わない。
    const ImGuiIO& io = ImGui::GetIO();
    if (viewportHovered) {
        const bool decrease = ImGui::IsKeyPressed(ImGuiKey_LeftBracket, true);
        const bool increase = ImGui::IsKeyPressed(ImGuiKey_RightBracket, true);
        if (heightStamp) {
            m_stamp->StepByKeys(decrease, increase, io.KeyShift);
        } else {
            m_state.StepBrushByKeys(decrease, increase, io.KeyShift);
        }
    }

    // 修飾キーによる一時上書き。
    m_sculpt->UpdateModifierOverride(viewportHovered);

    math::Vector3      hitWorld;
    scene::GameObject* hitGO = nullptr;
    m_state.isHovering = viewportHovered && m_state.active
        && RaycastTerrain(scene, camera, viewportMin, viewportSize, hitWorld, hitGO);
    if (m_state.isHovering) {
        m_state.hitPoint   = hitWorld;
        m_state.hitTerrain = hitGO;
    } else {
        // ヒットなしでもブラシ円は最後のヒット位置に残す (移動の遅延を自然に見せる)。
        m_state.hitTerrain = nullptr;
    }

    const bool mousePressed  = viewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const bool mouseHeld     = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool mouseReleased = ImGui::IsMouseReleased(ImGuiMouseButton_Left);

    // ブラシではなく専用の操作を持つ対象: 高さスタンプ・配置ブラシ・Ramp。
    if (heightStamp) {
        m_stamp->PasteAtHit(context, mousePressed);
        const bool overTarget = m_state.hitTerrain && m_state.hitTerrain->instanceId == m_state.targetTerrainId;
        if (m_state.isHovering && overTarget) {
            m_stamp->DrawPreview(viewportMin, viewportSize, camera);
        }
        return;
    }

    if (scatterPaint) {
        const bool drawRing = m_instances->UpdateBrush(context, camera, viewportMin, viewportSize, mousePressed, mouseHeld, viewportHovered);
        if (drawRing) {
            DrawBrushPreview(viewportMin, viewportSize, camera);
        }
        return;
    }

    if (m_state.mode == Mode::Sculpt && m_sculpt->IsRamp()) {
        m_sculpt->UpdateRamp(context, m_stroke, mousePressed, mouseReleased || (!mouseHeld && m_sculpt->IsRampDragging()));
        if (m_sculpt->IsRampDragging()) {
            m_sculpt->DrawRampPreview(viewportMin, viewportSize, camera);
        } else if (m_state.isHovering) {
            DrawBrushPreview(viewportMin, viewportSize, camera);
        }
        return;
    }

    // 草の塗布は、カーソル下の地形に有効な Fiber の層があるときだけ行う。
    const bool grassPaint = m_state.IsGrassPaint();
    const bool overTarget = m_state.hitTerrain && m_state.hitTerrain->instanceId == m_state.targetTerrainId;
    const auto* fiber = grassPaint && overTarget ? m_state.hitTerrain->GetComponent<scene::FiberComponent>() : nullptr;
    const bool grassReady = !grassPaint || (fiber && fiber->m_enabled && fiber->m_terrainLayer >= 0);
    if (mouseHeld && m_state.isHovering && m_state.hitTerrain && grassReady) {
        FBZZ_PROFILE_SCOPE("TerrainTool::ApplyDab");
        auto* terrainComp = m_state.hitTerrain->GetComponent<scene::TerrainComponent>();
        assert(terrainComp && "A hit was detected but there is no TerrainComponent: bug in RaycastTerrainHeightfield");
        int grassLayer = -1;
        if (grassPaint) {
            grassLayer = TerrainGrassSection::ResolvePaintLayer(
                m_grass->IsErasing(io.KeyCtrl), m_grass->EraseLayer(), fiber->m_terrainLayer, terrainComp->LayerCount());
            if (grassLayer < 0) {
                return;
            }
        }
        m_stroke.BeginIfIdle();
        const math::Vector3 hitLocal = ToTerrainLocal(m_state.hitTerrain->transform, m_state.hitPoint);
        const TerrainDabInput dab{scene, *m_state.hitTerrain, *terrainComp, m_state.hitPoint, hitLocal,
            m_state.brush, dt, io.KeyCtrl, m_stroke};

        // ブラシ範囲に重なる全 Terrain を編集する (モードごとの ApplyDab が列挙する)。
        bool changed = false;
        switch (m_state.mode) {
        case Mode::Sculpt:
            changed = m_sculpt->ApplyDab(dab);
            break;
        case Mode::Paint:
            changed = grassPaint ? m_paint->ApplyGrassDab(dab, grassLayer) : m_paint->ApplyMaterialDab(dab);
            break;
        case Mode::Hole:
            changed = m_hole->ApplyDab(dab);
            break;
        }
        m_stroke.AdvanceStep();
        if (changed && markDirty) {
            markDirty();
        }
    }

    if (mouseReleased || (!mouseHeld && m_stroke.IsActive())) {
        m_sculpt->EndStroke();
        if (m_stroke.IsActive()) {
            // Paint は形状に影響しないのでコライダーを作り直さない。
            m_stroke.Commit(context, TerrainToolStrokeLabel(m_state), m_state.mode != Mode::Paint);
        }
    }

    if (m_state.isHovering) {
        DrawBrushPreview(viewportMin, viewportSize, camera);
    }
}

bool TerrainTool::RaycastTerrain(
    scene::Scene&           scene,
    const renderer::Camera& camera,
    const ImVec2&           viewportMin,
    const ImVec2&           viewportSize,
    math::Vector3&          outHitWorld,
    scene::GameObject*&     outGO) const
{
    const ImVec2 mouse = ImGui::GetMousePos();
    const math::Ray ray = camera.MakeScreenRay(
        {mouse.x - viewportMin.x, mouse.y - viewportMin.y}, {viewportSize.x, viewportSize.y});
    return RaycastTerrainScene(scene, ray, outHitWorld, outGO);
}

void TerrainTool::DrawBrushPreview(
    const ImVec2&           viewportMin,
    const ImVec2&           viewportSize,
    const renderer::Camera& camera) const
{
    if (!m_state.hitTerrain) {
        return;
    }

    // モードごとに色を変える。配置ブラシは Add / Erase と半径の文字も添える。
    const bool ctrlHeld = ImGui::GetIO().KeyCtrl;
    TerrainBrushRing ring;
    if (m_state.IsInstancePaint()) {
        ring = m_instances->MakeBrushRing(ctrlHeld);
    } else {
        ring.terrain = m_state.hitTerrain;
        ring.centerWorld = m_state.hitPoint;
        ring.radius = m_state.brush.radius;
        ring.color = IM_COL32(255, 220, 50, 220);
        if (m_state.mode == Mode::Paint) {
            ring.color = IM_COL32(50, 200, 255, 220);
        } else if (m_state.mode == Mode::Hole) {
            ring.color = m_hole->IsFilling(ctrlHeld) ? IM_COL32(120, 255, 120, 220) : IM_COL32(255, 80, 80, 220);
        }
    }
    DrawTerrainBrushRing(ring, viewportMin, viewportSize, camera);
}

void TerrainTool::DrawSculptContent()
{
    m_sculpt->DrawContent();
}

void TerrainTool::DrawPaintContent(EditorContext& context)
{
    auto& scene = *context.activeScene;
    m_paint->DrawTargetCombo(context, m_stroke);
    if (m_state.paintTarget == TerrainPaintTarget::Materials) {
        m_paint->DrawMaterialLayers(scene);
        return;
    }

    // 地面以外の対象は、操作先の地形を選んでから対象ごとの内容を描く。
    auto* terrain = DrawTargetTerrain(scene);
    if (m_state.paintTarget == TerrainPaintTarget::HeightMap) {
        m_stamp->DrawContent();
    } else if (m_state.paintTarget == TerrainPaintTarget::Grass) {
        m_grass->DrawPaintContent(context, terrain);
    } else {
        m_instances->DrawContent(context, terrain);
    }
}

void TerrainTool::DrawHoleContent(scene::Scene& scene)
{
    m_hole->DrawContent(scene);
}

void TerrainTool::DrawBrushSettings()
{
    if (m_state.IsHeightStampPaint()) {
        return;
    }
    ImGui::Spacing();
    ImGui::SeparatorText("Brush Settings");
    const ImGuiSliderFlags radiusFlags = ImGuiSliderFlags_AlwaysClamp
        | (m_state.mode == TerrainToolMode::Paint ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None);
    ImGui::SliderFloat("Radius", &m_state.brush.radius, 0.5f, m_state.BrushRadiusLimit(), "%.1f", radiusFlags);
    if (m_state.IsInstancePaint()) {
        ImGui::TextDisabled("[ / ] : Radius in meters");
        return;
    }
    ImGui::SliderFloat("Strength", &m_state.brush.strength, 0.001f, 1.0f, "%.3f");
    ImGui::TextDisabled("[ / ] : Radius    Shift+[ / ] : Strength");
    const char* falloffNames[] = { "Linear", "Smooth", "Gaussian" };
    int falloffIndex = static_cast<int>(m_state.brush.falloff);
    if (ImGui::Combo("Falloff", &falloffIndex, falloffNames, 3)) {
        m_state.brush.falloff = static_cast<FalloffType>(falloffIndex);
    }
}

scene::GameObject* TerrainTool::DrawTargetTerrain(scene::Scene& scene)
{
    const auto generation = scene.GetRenderSceneGeneration();
    if (m_state.targetSceneGeneration != generation) {
        m_state.targetSceneGeneration = generation;
        m_state.targetTerrainId.clear();
        ClearAuthoringStatus();
        m_scatter->ResetForScene();
    }

    scene::GameObject* targetObject = nullptr;
    scene::GameObject* soleTerrain = nullptr;
    size_t terrainCount = 0;
    for (scene::EntityID id : scene.GetEntities<scene::TerrainComponent>()) {
        auto* object = scene.GetGameObject(id);
        const auto* terrain = scene.GetComponent<scene::TerrainComponent>(id);
        if (!object || !terrain || !terrain->enabled) {
            continue;
        }
        soleTerrain = object;
        ++terrainCount;
        if (object->instanceId == m_state.targetTerrainId) {
            targetObject = object;
        }
    }
    if (m_state.targetTerrainId.empty() && terrainCount == 1) {
        targetObject = soleTerrain;
        m_state.targetTerrainId = targetObject->instanceId;
    }

    const std::string preview = targetObject ? TerrainToolObjectLabel(*targetObject)
        : m_state.targetTerrainId.empty() ? "Select terrain..." : "Target unavailable";
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##HeightMapTarget", preview.c_str())) {
        for (scene::EntityID id : scene.GetEntities<scene::TerrainComponent>()) {
            auto* object = scene.GetGameObject(id);
            const auto* terrain = scene.GetComponent<scene::TerrainComponent>(id);
            if (!object || !terrain || !terrain->enabled) {
                continue;
            }
            const bool selected = object->instanceId == m_state.targetTerrainId;
            ImGui::PushID(object->instanceId.c_str());
            if (ImGui::Selectable(TerrainToolObjectLabel(*object).c_str(), selected)) {
                if (m_state.targetTerrainId != object->instanceId) {
                    m_instances->ClearArea();
                }
                m_state.targetTerrainId = object->instanceId;
                targetObject = object;
                ClearAuthoringStatus();
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!targetObject) {
        ImGui::TextWrapped(terrainCount == 0 ? "No enabled terrain in this scene."
            : "Choose the terrain to edit.");
        return nullptr;
    }

    const auto* terrain = targetObject->GetComponent<scene::TerrainComponent>();
    ImGui::Text("Resolution: %d x %d", terrain->columns, terrain->rows);
    ImGui::Text("Cell Size: %.3f m   Max Height: %.1f m", terrain->cellSize, terrain->maxHeight);
    ImGui::Text("Local Size: %.1f x %.1f m", (terrain->columns - 1) * terrain->cellSize,
        (terrain->rows - 1) * terrain->cellSize);
    return targetObject;
}

void TerrainTool::DrawAuthoringSection(EditorContext& context)
{
    if (!context.activeScene || !ImGui::CollapsingHeader("Terrain Authoring", ImGuiTreeNodeFlags_DefaultOpen)) {
        return;
    }
    ImGui::PushID("TerrainAuthoring");
    ImGui::TextDisabled("Target Terrain");
    auto* targetObject = DrawTargetTerrain(*context.activeScene);
    m_heightMap->Draw(context, targetObject);
    m_biome->Draw(context, targetObject);
    m_maps->Draw(context, targetObject, *m_recipe, *m_flow);
    m_scatter->DrawBakeSection(context, targetObject, *m_maps);
    ImGui::PopID();
}

void TerrainTool::OnEditorGUI(EditorContext& context)
{
    if (!context.activeScene) {
        return;
    }
    auto& scene = *context.activeScene;

    const ImGuiViewport* mainVP = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        { mainVP->WorkPos.x + mainVP->WorkSize.x - 230.0f,
          mainVP->WorkPos.y + mainVP->WorkSize.y - 10.0f },
        ImGuiCond_FirstUseEver, { 1.0f, 1.0f });
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::SetNextWindowSize({ 260.0f, 0.0f }, ImGuiCond_FirstUseEver);
    if (m_instances->ConsumeFocusRequest()) {
        ImGui::SetNextWindowFocus();
    }
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
    const char* windowTitle = m_state.active ? "Terrain Tool###TerrainTool" : "Terrain Tool [OFF]###TerrainTool";
    if (!ImGui::Begin(windowTitle, nullptr, kFlags)) {
        ImGui::End();
        return;
    }

    ImGui::PushStyleColor(ImGuiCol_Button, m_state.active
        ? ImVec4(0.2f, 0.6f, 0.2f, 1.0f) : ImVec4(0.4f, 0.4f, 0.4f, 1.0f));
    if (ImGui::Button(m_state.active ? "  Active  " : " Inactive ", { -1.0f, 0.0f })) {
        m_state.active = !m_state.active;
    }
    ImGui::PopStyleColor();
    if (!m_state.active) {
        ImGui::BeginDisabled();
    }

    {
        struct ModeButton {
            TerrainToolMode mode; ///< ボタンが切り替えるモード。
            const char* label; ///< ボタンの表示名。
            ThemeColor color; ///< ボタンのテーマ色。
        };
        constexpr ModeButton kModes[] = {
            { TerrainToolMode::Sculpt, "Sculpt", ThemeColor::Success },
            { TerrainToolMode::Paint,  "Paint",  ThemeColor::AccentActive },
            { TerrainToolMode::Hole,   "Hole",   ThemeColor::Secondary },
        };
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float width = (ImGui::GetContentRegionAvail().x - spacing * 2.0f) / 3.0f;
        for (size_t i = 0; i < std::size(kModes); ++i) {
            if (i > 0) {
                ImGui::SameLine();
            }
            const bool active = m_state.mode == kModes[i].mode;
            if (active) {
                ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(kModes[i].color));
            }
            if (ImGui::Button(kModes[i].label, { width, 0.0f })) {
                m_state.mode = kModes[i].mode;
            }
            if (active) {
                ImGui::PopStyleColor();
            }
        }
    }
    ImGui::Spacing();

    switch (m_state.mode) {
    case Mode::Sculpt:
        DrawSculptContent();
        break;
    case Mode::Paint:
        DrawPaintContent(context);
        break;
    case Mode::Hole:
        DrawHoleContent(scene);
        break;
    }

    DrawBrushSettings();

    if (!m_state.active) {
        ImGui::EndDisabled();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    DrawAuthoringSection(context);
    ImGui::End();
}

} // namespace fbzz::editor
