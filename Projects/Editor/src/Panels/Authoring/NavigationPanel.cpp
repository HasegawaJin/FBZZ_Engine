/// @file    NavigationPanel.cpp
/// @brief   NavMesh Surface 一覧・一括ベイク・ベイク診断・オーバーレイ設定の ImGui 実装。
/// @author  Hasegawa Jin
/// @date    2026-08-23
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/Panels/Authoring/NavigationPanel.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshModifierComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshOffMeshLinkComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Systems/Navigation/NavMeshBakeSystem.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

namespace fbzz::editor {

namespace {

constexpr ImVec4 kWarnColor = { 1.00f, 0.72f, 0.20f, 1.00f };
constexpr ImVec4 kErrColor  = { 1.00f, 0.42f, 0.35f, 1.00f };
constexpr ImVec4 kOkColor   = { 0.45f, 0.90f, 0.55f, 1.00f };
constexpr ImVec4 kDimColor  = { 0.62f, 0.62f, 0.62f, 1.00f };

/// ハッシュ再計算の間隔 [秒]。Terrain の heightData 全体を畳むので毎フレームは回さない。
constexpr double kStaleCheckInterval = 0.5;

const char* kDrawModeNames[] = { "Solid", "Transparent", "Areas", "Portals", "Voxels" };

/// 描画モードごとの凡例。色の意味を絵の外に置かないと、Voxels の 5 色は当てずっぽうになる。
void DrawLegend(scene::NavMeshDrawMode mode)
{
    struct Entry {
        ImVec4 color;
        const char* text;
    };
    static const Entry kSolid[] = {
        { { 0.30f, 0.62f, 0.98f, 1.0f }, "Walkable surface" },
        { { 1.00f, 0.58f, 0.12f, 1.0f }, "Outer edge (NavMesh border / hole)" },
        { { 0.85f, 0.40f, 1.00f, 1.0f }, "Off-Mesh Link" },
    };
    static const Entry kAreas[] = {
        { { 0.16f, 0.52f, 0.95f, 1.0f }, "Area 0 (default)" },
        { { 0.30f, 0.85f, 0.40f, 1.0f }, "Area 1" },
        { { 0.95f, 0.75f, 0.20f, 1.0f }, "Area 2" },
        { { 0.90f, 0.35f, 0.30f, 1.0f }, "Area 3" },
    };
    static const Entry kPortals[] = {
        { { 0.25f, 1.00f, 0.85f, 1.0f }, "Portal (edge shared with an adjacent polygon)" },
        { { 1.00f, 0.58f, 0.12f, 1.0f }, "Outer edge (no connection)" },
    };
    static const Entry kVoxels[] = {
        { { 0.20f, 0.75f, 0.35f, 1.0f }, "Walkable" },
        { { 0.95f, 0.60f, 0.10f, 1.0f }, "Steep slope (exceeds Max Slope)" },
        { { 0.90f, 0.35f, 0.85f, 1.0f }, "Step (exceeds Max Climb)" },
        { { 0.92f, 0.18f, 0.18f, 1.0f }, "Obstacle (NotWalkable Modifier)" },
        { { 0.25f, 0.55f, 0.95f, 1.0f }, "Insufficient radius (eroded by Agent Radius)" },
    };

    const Entry* entries = kSolid;
    int count = static_cast<int>(std::size(kSolid));
    switch (mode) {
    case scene::NavMeshDrawMode::Areas:
        entries = kAreas;
        count = static_cast<int>(std::size(kAreas));
        break;
    case scene::NavMeshDrawMode::Portals:
        entries = kPortals;
        count = static_cast<int>(std::size(kPortals));
        break;
    case scene::NavMeshDrawMode::Voxels:
        entries = kVoxels;
        count = static_cast<int>(std::size(kVoxels));
        break;
    default:
        break;
    }

    for (int i = 0; i < count; ++i) {
        ImGui::PushID(i);
        ImGui::ColorButton("##legend", entries[i].color,
                           ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                           ImVec2(12.0f, 12.0f));
        ImGui::PopID();
        ImGui::SameLine();
        ImGui::TextColored(kDimColor, "%s", LOCT(entries[i].text));
    }
}

const char* BakeStateLabel(const scene::NavMeshSurfaceComponent& surface, ImVec4& outColor)
{
    if (surface.bakeState == scene::NavMeshBakeState::Baking) {
        outColor = kWarnColor;
        return "Baking";
    }
    if (surface.needsBake) {
        outColor = kWarnColor;
        return "Queued";
    }
    if (!surface.bakeStats.failReason.empty()) {
        outColor = kErrColor;
        return "Failed";
    }
    if (surface.navMesh.IsValid()) {
        outColor = kOkColor;
        return "Baked";
    }
    outColor = kDimColor;
    return "Not baked";
}

/// Agent Radius が Cell Size に対して小さすぎると侵食が 1 セルも起きない。
/// Recast と同じく削り幅は整数セル単位なので、設定した値が黙って無視される。
bool ErosionIsInactive(const scene::NavMeshSurfaceComponent& surface)
{
    const float cellSize = std::max(0.1f, surface.cellSize);
    return static_cast<int>((std::max(0.0f, surface.agentRadius) / cellSize) * 2.0f) <= 0;
}

} // namespace

void NavigationPanel::OnRenderContent(EditorContext& ctx)
{
    if (!ctx.HasActiveScene()) {
        ImGui::TextColored(kDimColor, LOCT("No scene is open."));
        return;
    }

    DrawToolbar(ctx);
    ImGui::Separator();
    DrawOverlaySettings(ctx);
    ImGui::Separator();
    RefreshStaleCache(ctx);
    DrawSurfaceList(ctx);
    ImGui::Separator();
    DrawAgentDiagnostics(ctx);
}

void NavigationPanel::DrawToolbar(EditorContext& ctx)
{
    scene::Scene& scene = *ctx.activeScene;

    int surfaceCount = 0;
    int bakingCount  = 0;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshSurfaceComponent>()) {
        auto* surface = scene.GetComponent<scene::NavMeshSurfaceComponent>(eid);
        if (!surface) {
            continue;
        }
        ++surfaceCount;
        if (surface->bakeState == scene::NavMeshBakeState::Baking || surface->needsBake) {
            ++bakingCount;
        }
    }

    ImGui::BeginDisabled(surfaceCount == 0 || bakingCount > 0);
    if (ImGui::Button("Bake All")) {
        int queued = 0;
        for (scene::EntityID eid : scene.GetEntities<scene::NavMeshSurfaceComponent>()) {
            auto* surface = scene.GetComponent<scene::NavMeshSurfaceComponent>(eid);
            if (!surface || !surface->enabled) {
                continue;
            }
            surface->needsBake = true;
            ++queued;
        }
        Toast::Info(std::to_string(queued) + LOCT(" NavMesh Surface(s) will be baked"));
    }
    ImGui::EndDisabled();
    ImGui::SetItemTooltip(LOCT("Re-bakes all enabled NavMesh Surfaces in the scene."));

    ImGui::SameLine();
    if (bakingCount > 0) {
        ImGui::TextColored(kWarnColor, "%d / %d baking...", bakingCount, surfaceCount);
    } else {
        ImGui::TextColored(kDimColor, "%d surface(s)", surfaceCount);
    }
}

void NavigationPanel::DrawOverlaySettings(EditorContext& ctx)
{
    auto& debugView = ctx.projectSettings.debugView;

    property::Checkbox("Show NavMesh", &debugView.showNavMesh);
    ImGui::SameLine();
    ImGui::Checkbox("AI Sensors", &debugView.showNavSensors);

    ImGui::BeginDisabled(!debugView.showNavMesh);
    int mode = static_cast<int>(debugView.navMeshDrawMode);
    ImGui::SetNextItemWidth(160.0f);
    if (property::Combo("Draw Mode", &mode, kDrawModeNames, static_cast<int>(std::size(kDrawModeNames)))) {
        debugView.navMeshDrawMode = static_cast<scene::NavMeshDrawMode>(mode);
    }
    ImGui::SetItemTooltip(
        LOCT("Solid: default that shows surfaces and outer edges\n"
             "Transparent: check height offsets against the terrain\n"
             "Areas: check the areaType painting of Modifiers\n"
             "Portals: check connections between polygons\n"
             "Voxels: check the bake's cell classification itself (only when the bake grid remains)"));

    ImGui::SetNextItemWidth(160.0f);
    property::DragFloat("Draw Distance", &debugView.navMeshDrawDistance, 1.0f, 0.0f, 2000.0f, "%.0f m");
    ImGui::SetItemTooltip(
        LOCT("Distance from the camera that draws the overlay. 0 means unlimited.\n"
             "Drawing far in a wide scene lets small distant polygons fill the screen\n"
             "and makes the nearby shapes unreadable (drawing cost also rises)."));

    if (debugView.navMeshDrawMode == scene::NavMeshDrawMode::Voxels) {
        ImGui::TextColored(kDimColor, LOCT("Voxels draws only around the camera (max 60 m)."));
    }

    ImGui::Spacing();
    DrawLegend(debugView.navMeshDrawMode);
    ImGui::EndDisabled();
}

void NavigationPanel::RefreshStaleCache(EditorContext& ctx)
{
    const double now = ImGui::GetTime();
    if (m_lastHashTime >= 0.0 && now - m_lastHashTime < kStaleCheckInterval) {
        return;
    }
    m_lastHashTime = now;

    m_sourceHashes.clear();
    scene::Scene& scene = *ctx.activeScene;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshSurfaceComponent>()) {
        m_sourceHashes[eid.index] = scene::HashNavMeshBakeSources(scene, eid);
    }
}

void NavigationPanel::DrawSurfaceList(EditorContext& ctx)
{
    scene::Scene& scene = *ctx.activeScene;

    bool any = false;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshSurfaceComponent>()) {
        auto* surface = scene.GetComponent<scene::NavMeshSurfaceComponent>(eid);
        auto* go      = scene.GetGameObject(eid);
        if (!surface || !go) {
            continue;
        }
        any = true;

        ImGui::PushID(static_cast<int>(eid.index));

        ImVec4 stateColor;
        const char* stateLabel = BakeStateLabel(*surface, stateColor);

        char header[192];
        std::snprintf(header, sizeof(header), "%s  (agentType %d)###surf",
                      go->name.c_str(), surface->agentTypeId);

        if (ImGui::CollapsingHeader(header, ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::Indent();
            ImGui::TextColored(stateColor, "%s", stateLabel);

            const bool busy = surface->needsBake
                           || surface->bakeState == scene::NavMeshBakeState::Baking;
            ImGui::BeginDisabled(busy);
            if (ImGui::Button("Bake")) {
                surface->needsBake = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("Select")) {
                SelectEntity(ctx, eid);
                ctx.requests.Post(request::FocusOnSelected{});
            }
            ImGui::SameLine();
            ImGui::Checkbox("Enabled", &surface->enabled);

            if (surface->bakeState == scene::NavMeshBakeState::Baking) {
                char label[32];
                std::snprintf(label, sizeof(label), "%d%%",
                              static_cast<int>(surface->bakeProgress * 100.0f));
                ImGui::ProgressBar(surface->bakeProgress, ImVec2(-1.0f, 0.0f), label);
            }

            const auto hashIt = m_sourceHashes.find(eid.index);
            const bool stale  = !busy && surface->navMesh.IsValid()
                             && hashIt != m_sourceHashes.end()
                             && hashIt->second != surface->bakedSourceHash;
            if (stale) {
                ImGui::TextColored(kWarnColor,
                    LOCT("\xe2\x9a\xa0 The terrain, a Modifier, or a setting changed after baking. Please re-bake"));
            }
            if (!surface->bakeStats.failReason.empty()) {
                ImGui::PushTextWrapPos(0.0f);
                ImGui::TextColored(kErrColor, "%s", surface->bakeStats.failReason.c_str());
                ImGui::PopTextWrapPos();
            }

            ImGui::Spacing();
            bool changed = false;
            static constexpr const char* kCollectNames[] = { "This Object", "Volume" };
            int collectIdx = static_cast<int>(surface->collectObjects);
            ImGui::SetNextItemWidth(160.0f);
            if (property::Combo("Collect Objects", &collectIdx, kCollectNames, 2)) {
                surface->collectObjects = static_cast<scene::NavMeshCollectObjects>(collectIdx);
                changed = true;
            }
            if (surface->collectObjects == scene::NavMeshCollectObjects::Volume) {
                changed |= widgets::DragVec3("Size", surface->size, 0.5f);
            }

            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragFloat("Cell Size", &surface->cellSize, 0.05f, 0.1f, 10.0f, "%.2f m");
            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragFloat("Max Slope", &surface->maxSlopeAngleDeg, 0.5f, 0.0f, 89.0f, "%.1f deg");
            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragFloat("Agent Radius", &surface->agentRadius, 0.05f, 0.0f, 5.0f, "%.2f m");
            ImGui::SetItemTooltip(LOCT("Erodes the walkable surface inward by this width (Recast walkableRadius)."));
            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragFloat("Agent Height", &surface->agentHeight, 0.05f, 0.1f, 10.0f, "%.2f m");
            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragFloat("Max Climb", &surface->maxClimb, 0.02f, 0.0f, 5.0f, "%.2f m");
            ImGui::SetItemTooltip(
                LOCT("Makes cells unwalkable where a step at the edge of a Walkable Modifier exceeds this height\n"
                     "(Recast walkableClimb). At 0, the top and bottom of a cliff become contiguous."));
            ImGui::SetNextItemWidth(160.0f);
            changed |= property::DragInt("Agent Type ID", &surface->agentTypeId, 1, 0, 31);

            if (ErosionIsInactive(*surface) && surface->agentRadius > 0.0f) {
                ImGui::TextColored(kWarnColor,
                    LOCT("\xe2\x9a\xa0 Agent Radius %.2f m is small relative to Cell Size %.2f m, so no erosion occurs "
                         "(Cell Size < %.2f m is required)"),
                    surface->agentRadius, surface->cellSize, surface->agentRadius * 2.0f);
            }

            if (changed && ctx.markSceneDirty) {
                ctx.markSceneDirty();
            }

            const scene::NavMeshBakeStats& stats = surface->bakeStats;
            if (stats.cellsX > 0) {
                ImGui::Spacing();
                ImGui::TextColored(kDimColor,
                    "%d polys / %.0f m\xc2\xb2 / %.2f s   grid %d x %d",
                    stats.polygonCount, stats.areaSquareMeters, stats.bakeSeconds,
                    stats.cellsX, stats.cellsZ);
                const int total = stats.cellsX * stats.cellsZ;
                const auto pct = [total](int n) {
                    return total > 0 ? 100.0f * static_cast<float>(n) / static_cast<float>(total) : 0.0f;
                };
                ImGui::TextColored(kDimColor,
                    "walkable %.0f%% / steep %.0f%% / step %.0f%% / blocked %.0f%% / eroded %.0f%%",
                    pct(stats.walkableCells), pct(stats.steepCells), pct(stats.stepCells),
                    pct(stats.obstructedCells), pct(stats.erodedCells));
                if (!surface->bakeDebug.IsValid())
                    ImGui::TextColored(kDimColor,
                        LOCT("The Voxels view is unavailable because the grid is large (increase Cell Size)"));
            }

            ImGui::Unindent();
        }
        ImGui::PopID();
    }

    if (!any) {
        ImGui::TextColored(kWarnColor, LOCT("There is no NavMesh Surface."));
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(kDimColor,
            LOCT("Add a NavMesh Surface to a GameObject with a Terrain, or attach a Walkable NavMesh Modifier to a floor GameObject."));
        ImGui::PopTextWrapPos();
    }
}

void NavigationPanel::DrawAgentDiagnostics(EditorContext& ctx)
{
    scene::Scene& scene = *ctx.activeScene;

    std::vector<int> surfaceTypes;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshSurfaceComponent>()) {
        auto* surface = scene.GetComponent<scene::NavMeshSurfaceComponent>(eid);
        if (surface && surface->enabled && surface->navMesh.IsValid()) {
            surfaceTypes.push_back(surface->agentTypeId);
        }
    }

    int agentCount = 0;
    std::vector<int> orphanTypes;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshAgentComponent>()) {
        auto* agent = scene.GetComponent<scene::NavMeshAgentComponent>(eid);
        if (!agent) {
            continue;
        }
        ++agentCount;
        if (std::find(surfaceTypes.begin(), surfaceTypes.end(), agent->agentTypeId) != surfaceTypes.end()) {
            continue;
        }
        if (std::find(orphanTypes.begin(), orphanTypes.end(), agent->agentTypeId) == orphanTypes.end()) {
            orphanTypes.push_back(agent->agentTypeId);
        }
    }

    int modifierCount = 0;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshModifierComponent>()) {
        if (scene.GetComponent<scene::NavMeshModifierComponent>(eid)) {
            ++modifierCount;
        }
    }
    int linkCount = 0;
    for (scene::EntityID eid : scene.GetEntities<scene::NavMeshOffMeshLinkComponent>()) {
        if (scene.GetComponent<scene::NavMeshOffMeshLinkComponent>(eid)) {
            ++linkCount;
        }
    }

    ImGui::TextColored(kDimColor, "Agents %d   Modifiers %d   Off-Mesh Links %d",
                       agentCount, modifierCount, linkCount);

    // agentTypeId が食い違うと A* は静かに経路なしを返す。Agent 側にも Surface 側にも
    // エラーは出ないので、両方を並べて見るこの画面が唯一の気付き所。
    for (int type : orphanTypes) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(kWarnColor,
            LOCT("\xe2\x9a\xa0 No baked Surface matches the Agent with agentTypeId=%d. "
                 "This Agent cannot find paths."), type);
        ImGui::PopTextWrapPos();
    }
}

} // namespace fbzz::editor
