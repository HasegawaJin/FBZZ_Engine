/// @file    ViewportOverlayMenu.cpp
/// @brief   Scene View に重ねる表示を選ぶポップアップ。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include "ViewportCommon.hpp"
#include "../../UI/PanelToolbar.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/Viewport/SceneOverlayCatalog.hpp>
#include <Core/Util/StringUtils.hpp>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::editor {

namespace {

char s_overlaySearch[64] = {}; ///< ポップアップの検索文字列。開くたびに空へ戻す。

/// @brief 物理ブロードフェーズの診断表示の設定欄。変更は Operator を通して反映する。
void DrawBroadphaseControls(EditorContext& ctx)
{
    auto& state = ctx.spatialDebugVisualization;
    auto settings = state.settings;
    ImGui::TextDisabled("%s", LOCT("Shows how the physics narrows down which objects may touch."));
    bool changed = ImGui::Checkbox(LOC("Show the broadphase"), &settings.enabled);
    ImGui::BeginDisabled(!settings.enabled);
    changed |= ImGui::Checkbox(LOC("Search tree (BVH)"), &settings.hierarchy);
    changed |= ImGui::Checkbox(LOC("Bounds of each object"), &settings.proxyBounds);
    changed |= ImGui::Checkbox(LOC("Pairs to be checked"), &settings.candidatePairs);
    ImGui::SetItemTooltip("%s", LOCT("Pairs found before the exact check. They are not contacts yet."));
    ImGui::PushItemWidth(ImGui::GetFontSize() * 10.0f);
    ImGui::BeginDisabled(!settings.hierarchy);
    changed |= ImGui::DragIntRange2(LOC("Depth of the tree"), &settings.minDepth, &settings.maxDepth, 1.0f, 0, 64);
    ImGui::EndDisabled();
    changed |= ImGui::Checkbox(LOC("Only the selected object"), &settings.selectedOnly);
    changed |= ImGui::DragInt(LOC("Lines to draw at most"), &settings.maxDrawCommands, 16.0f, 1, 4096);
    changed |= ImGui::Checkbox(LOC("Hide what is behind objects"), &settings.depthTest);
    ImGui::PopItemWidth();
    ImGui::EndDisabled();
    if (changed) {
        settings.Clamp();
        OpArgs args;
        args.Set("enabled", settings.enabled);
        args.Set("hierarchy", settings.hierarchy);
        args.Set("proxy_bounds", settings.proxyBounds);
        args.Set("candidate_pairs", settings.candidatePairs);
        args.Set("min_depth", settings.minDepth);
        args.Set("max_depth", settings.maxDepth);
        args.Set("max_draw_commands", settings.maxDrawCommands);
        args.Set("selected_only", settings.selectedOnly);
        args.Set("depth_test", settings.depthTest);
        RunOperator(ctx, "render.set_spatial_debug", args);
    }

    // 何も描かれないときに、設定のせいか、物理の側に描くものが無いのかを見分けられるようにする。
    const auto& current = state.settings;
    if (current.enabled) {
        ImGui::TextDisabled("%s", current.AnyCapture() ? state.status.c_str() : LOCT("Choose what to draw."));
    }
    ImGui::TextColored({0.25f, 0.65f, 1.0f, 1.0f}, "%s", LOCT("Blue: does not move"));
    ImGui::TextColored({1.0f, 0.65f, 0.2f, 1.0f}, "%s", LOCT("Orange: moves"));
    ImGui::TextColored({0.55f, 0.55f, 0.65f, 1.0f}, "%s", LOCT("Gray: search tree"));
    ImGui::TextColored({1.0f, 0.9f, 0.2f, 1.0f}, "%s", LOCT("Yellow: pairs to be checked"));
}

/// @brief シーンのアイコンを、種類ごとに切り替える。
void DrawIconTypes(EditorContext& ctx)
{
    for (int type = 0; type < SceneIconTypeCount(); ++type) {
        bool visible = IsSceneIconTypeVisible(ctx, type);
        ImGui::PushID(type);
        if (ImGui::Checkbox(LOC(SceneIconTypeLabel(type)), &visible)) {
            SetSceneIconTypeVisible(ctx, type, visible);
        }
        ImGui::PopID();
    }
}

/// @brief 重ねる表示ではなく、Scene View の描き方と動かし方を変える設定を出す。
void DrawSceneViewOptions(EditorContext& ctx)
{
    ImGui::Checkbox(LOC("Occlusion Culling"), &ctx.sceneViewOcclusionCulling);
    ImGui::SetItemTooltip("%s", LOCT("Excludes drawing candidates hidden by terrain or opaque meshes in the Scene View.\n"
                                     "Candidates whose occlusion cannot be confirmed are drawn. Disabled by default."));
    ImGui::Checkbox(LOC("Game Camera Culling"), &ctx.sceneViewGameCameraCulling);
    ImGui::SetItemTooltip("%s", LOCT("Culls the Scene View with the game camera's frustum and occlusion.\n"
                                     "Lets you check from above what is outside or hidden from the game camera's view."));
    ImGui::Checkbox(LOC("GPU Frustum Culling"), &ctx.gpuFrustumCulling);
    ImGui::SetItemTooltip("%s", LOCT("Tests the frustum of regular meshes on the GPU together with the Hi-Z occlusion test.\n"
                                     "Stats shows the CPU and GPU time of the culling while this is on."));
    ImGui::Separator();
    ImGui::Checkbox(LOC("Surface snap aligns to normal"), &ctx.surfaceSnapAlignToNormal);
    ImGui::SetItemTooltip("%s", LOCT("Ctrl+Shift drag: also rotate the object so its up axis matches the surface normal"));
}

/// @brief NavMesh の描き方を選ぶ。表示を入れた流れのまま選べるよう、チェックのすぐ下に置く。
void DrawNavMeshMode(EditorContext& ctx)
{
    const char* modes[] = {LOCT("Solid"), LOCT("Transparent"), LOCT("Areas"), LOCT("Portals"), LOCT("Voxels")};
    int mode = static_cast<int>(ctx.projectSettings.debugView.navMeshDrawMode);
    ImGui::Indent();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
    if (ImGui::Combo("##navmesh_draw_mode", &mode, modes, IM_ARRAYSIZE(modes))) {
        ctx.projectSettings.debugView.navMeshDrawMode = static_cast<scene::NavMeshDrawMode>(mode);
    }
    ImGui::SetItemTooltip("%s", LOCT("Solid: surface and outer edge / Areas: areaType painting /\n"
                                     "Portals: polygon connections / Voxels: bake cell classification"));
    ImGui::Unindent();
}

/// @brief 直前の項目の右へ、この区分を描く線の色を出す。
void DrawOverlayColor(const math::Vector4& color)
{
    ImGui::SameLine();
    const float size = ImGui::GetFontSize() * 0.7f;
    const ImVec2 cursor = ImGui::GetCursorScreenPos();
    const float top = cursor.y + (ImGui::GetFrameHeight() - size) * 0.5f;
    ImGui::GetWindowDrawList()->AddRectFilled({cursor.x, top}, {cursor.x + size, top + size},
        ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, 1.0f)), size * 0.2f);
    ImGui::Dummy({size, ImGui::GetFrameHeight()});
}

void DrawOverlayCheckbox(EditorContext& ctx, const SceneOverlay& overlay)
{
    // 普段は出さない表示が入っていたら色を付ける。消し忘れを、一覧を読まずに見つけられるようにする。
    bool& value = overlay.value(ctx);
    const bool extra = value && !overlay.standard;
    if (extra) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Accent));
    }
    const SceneOverlay* covering = overlay.coveredByKey != nullptr ? FindSceneOverlay(overlay.coveredByKey) : nullptr;
    const bool covered = covering != nullptr && covering->value(ctx);
    ImGui::BeginDisabled(covered);
    ImGui::Checkbox(LOC(overlay.label), &value);
    ImGui::EndDisabled();
    if (extra) {
        ImGui::PopStyleColor();
    }
    if (covered) {
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(LOCT("Already included in \"%s\"."), LOCT(covering->label));
        }
    }
    else if (overlay.tooltip != nullptr) {
        ImGui::SetItemTooltip("%s", LOCT(overlay.tooltip));
    }
    if (overlay.color.w > 0.0f) {
        DrawOverlayColor(overlay.color);
    }
}

/// @brief 小見出しの付いた子の項目を、見出しごとの列に並べる。
void DrawHeadedOverlays(EditorContext& ctx, const SceneOverlay& parent)
{
    const auto isHeadedChild = [&parent](const SceneOverlay& overlay) {
        return overlay.parentKey != nullptr && overlay.heading != nullptr && std::string_view(parent.key) == overlay.parentKey;
    };
    std::vector<const char*> headings;
    for (const SceneOverlay& overlay : SceneOverlays()) {
        if (isHeadedChild(overlay) && (headings.empty() || std::string_view(headings.back()) != overlay.heading)) {
            headings.push_back(overlay.heading);
        }
    }
    for (const char* heading : headings) {
        if (heading != headings.front()) {
            ImGui::SameLine(0.0f, ImGui::GetFontSize());
        }
        ImGui::BeginGroup();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", LOCT(heading));
        for (const SceneOverlay& overlay : SceneOverlays()) {
            if (isHeadedChild(overlay) && std::string_view(heading) == overlay.heading) {
                DrawOverlayCheckbox(ctx, overlay);
            }
        }
        ImGui::EndGroup();
    }
}

/// @brief 当たり判定の絞り込みで隠している区分があれば知らせ、まとめて戻せるようにする。
/// @note 「当たらない」を調べているときに、絞り込みの消し忘れを当たり判定が無いのと見間違えないようにするため。
void DrawColliderFilterNotice(EditorContext& ctx)
{
    const int hidden = CountHiddenColliderKinds(ctx);
    if (hidden == 0) {
        return;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), LOCT("%d kinds are hidden"), hidden);
    ImGui::SameLine();
    if (ImGui::Button(LOC("Show all kinds"))) {
        const bool selectedOnly = ctx.projectSettings.debugView.colliderFilter.selectedOnly;
        ctx.projectSettings.debugView.colliderFilter = {};
        ctx.projectSettings.debugView.colliderFilter.selectedOnly = selectedOnly;
    }
}

/// @brief 表示 1 つと、それが出ている間だけ意味を持つ子の項目を並べる。
void DrawOverlayWithChildren(EditorContext& ctx, const SceneOverlay& overlay)
{
    DrawOverlayCheckbox(ctx, overlay);
    if (!overlay.value(ctx)) {
        return;
    }
    if (std::string_view(overlay.key) == "navMesh") {
        DrawNavMeshMode(ctx);
    }
    ImGui::Indent();
    DrawHeadedOverlays(ctx, overlay);
    if (overlay.group == SceneOverlayGroup::COLLISION) {
        DrawColliderFilterNotice(ctx);
    }
    for (const SceneOverlay& child : SceneOverlays()) {
        if (child.parentKey != nullptr && child.heading == nullptr && std::string_view(overlay.key) == child.parentKey) {
            DrawOverlayCheckbox(ctx, child);
        }
    }
    ImGui::Unindent();
}

void DrawOverlayGroup(EditorContext& ctx, SceneOverlayGroup group)
{
    ImGui::TextDisabled("%s", LOCT(SceneOverlayGroupLabel(group)));
    for (const SceneOverlay& overlay : SceneOverlays()) {
        if (overlay.group == group && overlay.parentKey == nullptr) {
            DrawOverlayWithChildren(ctx, overlay);
        }
    }
    ImGui::Spacing();
}

/// @brief 検索に合う表示だけを、見出しを付けずに並べる。
void DrawOverlaySearchResults(EditorContext& ctx, const std::string& search)
{
    bool found = false;
    for (const SceneOverlay& overlay : SceneOverlays()) {
        // 日本語で表示していても、英語の名前を覚えている人が探せるようにする。
        const bool matches = util::StringUtils::ContainsCI(overlay.label, search) || util::StringUtils::ContainsCI(LOCT(overlay.label), search);
        if (matches) {
            DrawOverlayCheckbox(ctx, overlay);
            found = true;
        }
    }
    if (!found) {
        ImGui::TextDisabled("%s", LOCT("Nothing matches the search."));
    }
}

/// @brief 用途ごとの組み合わせをボタンで並べる。
void DrawOverlayPresets(EditorContext& ctx)
{
    bool first = true;
    for (const SceneOverlayPreset& preset : SceneOverlayPresets()) {
        if (!first) {
            ImGui::SameLine();
        }
        first = false;
        const bool active = IsSceneOverlayPresetActive(ctx, preset.id);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::AccentActive));
        }
        if (ImGui::Button(LOC(preset.label))) {
            OpArgs args;
            args.Set("preset", std::string(preset.id));
            RunOperator(ctx, "viewport.overlays.preset", args);
        }
        if (active) {
            ImGui::PopStyleColor();
        }
        ImGui::SetItemTooltip("%s", LOCT(preset.tooltip));
    }
}

void DrawOverlayPopup(EditorContext& ctx)
{
    if (ImGui::IsWindowAppearing()) {
        s_overlaySearch[0] = '\0';
        ImGui::SetKeyboardFocusHere();
    }
    toolbar::SearchField("##overlaySearch", "Search overlays...", s_overlaySearch, sizeof(s_overlaySearch), ImGui::GetFontSize() * 24.0f);
    DrawOverlayPresets(ctx);
    ImGui::Separator();
    if (s_overlaySearch[0] != '\0') {
        DrawOverlaySearchResults(ctx, s_overlaySearch);
        return;
    }

    // 縦 1 列では画面の高さに収まらない。2 列に分け、スクロールせずに全体を見渡せるようにする。
    if (ImGui::BeginTable("##overlayGroups", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInnerV)) {
        ImGui::TableNextColumn();
        DrawOverlayGroup(ctx, SceneOverlayGroup::GENERAL);
        DrawOverlayGroup(ctx, SceneOverlayGroup::COLLISION);
        DrawOverlayGroup(ctx, SceneOverlayGroup::PHYSICS);
        ImGui::TableNextColumn();
        DrawOverlayGroup(ctx, SceneOverlayGroup::NAVIGATION);
        DrawOverlayGroup(ctx, SceneOverlayGroup::ANIMATION);
        DrawOverlayGroup(ctx, SceneOverlayGroup::EFFECTS);
        DrawOverlayGroup(ctx, SceneOverlayGroup::RENDERING);
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (ImGui::BeginMenu(LOC("Icon types"), ctx.showSceneIcons)) {
        DrawIconTypes(ctx);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(LOC("Physics broadphase"))) {
        DrawBroadphaseControls(ctx);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu(LOC("Scene View options"))) {
        DrawSceneViewOptions(ctx);
        ImGui::EndMenu();
    }
}

} // namespace

void DrawOverlayMenu(EditorContext& ctx, const ImVec4& surface)
{
    const int extra = CountExtraSceneOverlays(ctx);
    std::string label = LOCT("Overlays");
    if (extra > 0) {
        label += " +" + std::to_string(extra);
    }
    label += " \xe2\x96\xbc###overlayMenu";
    ImGui::PushStyleColor(ImGuiCol_Button, extra > 0 ? EditorTheme::Color(ThemeColor::AccentActive) : surface);
    if (ImGui::SmallButton(label.c_str())) {
        ImGui::OpenPopup("##overlays_popup");
    }
    ImGui::PopStyleColor();
    if (extra > 0) {
        ImGui::SetItemTooltip(LOCT("%d overlays that are not usually shown are on."), extra);
    } else {
        ImGui::SetItemTooltip("%s", LOCT("Choose what to draw over the scene."));
    }
    if (ImGui::BeginPopup("##overlays_popup")) {
        DrawOverlayPopup(ctx);
        ImGui::EndPopup();
    }
}

} // namespace fbzz::editor
