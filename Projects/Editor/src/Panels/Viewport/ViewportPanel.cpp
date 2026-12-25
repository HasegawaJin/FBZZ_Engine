/// @file    ViewportPanel.cpp
/// @brief   Scene / Game / UI Viewport のレイアウトと入力ルーティング。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include "ViewportCommon.hpp"
#include <bit>
#include "../Authoring/MapToolCommon.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Panels/Authoring/WorldAuthoringPanel.hpp>
#include <Editor/UI/Widgets/DragDropSet.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Viewport/GameViewportOptions.hpp>
#include <Editor/Viewport/SceneOverlayCatalog.hpp>
#include <Editor/Scene/Editing/SceneEditUtils.hpp>
#include <Editor/Viewport/ViewportCamera.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Core/Util/StringUtils.hpp>
#include <cstdio>
#include <iterator>
#include <string_view>
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <Core/Util/PathUtil.hpp>

namespace fbzz::editor {

void RegisterViewportViewOperators(OperatorRegistry& registry)
{
    for (const bool configure : {false, true}) {
        EditorOperator op;
        op.id = configure ? "viewport.overlays.configure" : "viewport.overlays.inspect";
        op.label = op.id;
        op.category = "Viewport";
        op.kind = configure ? OpKind::Action : OpKind::Query;
        op.dialog = OpDialog::NONE;
        op.desc = "Queries and changes the Scene View Overlays (Colliders, Wheel Colliders, Grid, Skeleton, NavMesh, etc.) and "
                  "the per-type display of scene icons. Only the specified items are changed.";
        if (configure) {
            for (const SceneOverlay& toggle : SceneOverlays()) {
                op.params.push_back({toggle.key, OpParamType::Bool, toggle.label, false, {}});
            }
            op.params.push_back({"iconType", OpParamType::String, "Icon key from inspect", false, {}});
            op.params.push_back({"iconVisible", OpParamType::Bool, "Visibility for iconType", false, {}});
        }
        op.exec = [configure](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            if (configure) {
                if (args.Has("iconType") != args.Has("iconVisible")) {
                    return OpResult::Err("BAD_ARG", "iconType/iconVisible");
                }
                if (args.Has("iconType")) {
                    const auto key = args.GetString("iconType");
                    int type = 0;
                    for (; type < SceneIconTypeCount(); ++type)
                        if (key == SceneIconTypeKey(type)) {
                            break;
                        }
                    if (type == SceneIconTypeCount()) {
                        return OpResult::Err("BAD_ARG", "iconType");
                    }
                    SetSceneIconTypeVisible(ctx, type, args.GetBool("iconVisible"));
                }
            }
            auto data = OpData::MakeObject();
            for (const SceneOverlay& toggle : SceneOverlays()) {
                bool& visible = toggle.value(ctx);
                if (configure) {
                    visible = args.GetBool(toggle.key, visible);
                }
                data.Set(toggle.key, visible);
            }
            auto icons = OpData::MakeObject();
            for (int type = 0; type < SceneIconTypeCount(); ++type) {
                icons.Set(SceneIconTypeKey(type), IsSceneIconTypeVisible(ctx, type));
            }
            data.Set("icons", std::move(icons));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }

    EditorOperator preset;
    preset.id = "viewport.overlays.preset";
    preset.label = preset.id;
    preset.category = "Viewport";
    preset.kind = OpKind::Action;
    preset.desc = "Switches every Scene View overlay at once to a set for one purpose: standard, collision, ai, render_load, or none.";
    OpParam presetParam;
    presetParam.name = "preset";
    presetParam.type = OpParamType::String;
    for (const SceneOverlayPreset& entry : SceneOverlayPresets()) {
        presetParam.enumValues.emplace_back(entry.id);
    }
    preset.params = {presetParam};
    preset.exec = [](OpContext& context, const OpArgs& args) {
        return ApplySceneOverlayPreset(context.ctx, args.GetString("preset")) ? OpResult::Ok() : OpResult::Err("BAD_ARG", "preset");
    };
    registry.Register(std::move(preset));

    EditorOperator input;
    input.id = "viewport.game.input";
    input.label = "Inspect Game View Input";
    input.category = "Viewport";
    input.kind = OpKind::Query;
    input.desc = "Returns the game input ownership, cursor settings and OS focus.";
    input.exec = [](OpContext& context, const OpArgs&) {
        const auto state = core::Cursor::GetState();
        auto data = OpData::MakeObject();
        data.Set("owner", core::ToString(state.inputOwner));
        data.Set("requestedLock", core::ToString(state.requested.lockMode));
        data.Set("requestedVisible", state.requested.visible);
        data.Set("effectiveLock", core::ToString(state.effective.lockMode));
        data.Set("effectiveVisible", state.effective.visible);
        data.Set("windowActive", state.windowActive);
        data.Set("reason", core::ToString(state.suspendedReason));
        data.Set("cursorOverride", context.ctx.playCursorOverride == EditorContext::PlayCursorOverride::Free ? "free" : "game");
        data.Set("physicalInputAllowed", core::Cursor::IsPhysicalInputAllowed());
        auto requests = OpData::MakeArray();
        for (std::size_t index = 0; index < core::Cursor::GetRequestCount(); ++index) {
            core::CursorRequestInfo request;
            if (!core::Cursor::GetRequest(index, request)) {
                break;
            }
            auto row = OpData::MakeObject();
            row.Set("id", request.id);
            row.Set("owner", request.owner);
            row.Set("label", request.label);
            row.Set("priority", request.priority);
            row.Set("lock", core::ToString(request.policy.lockMode));
            row.Set("visible", request.policy.visible);
            row.Set("active", request.active);
            requests.Push(std::move(row));
        }
        data.Set("requests", std::move(requests));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(input));

    EditorOperator control;
    control.id = "viewport.game.input_control";
    control.label = "Control Game View Input";
    control.category = "Viewport";
    control.kind = OpKind::Action;
    control.desc = "Focuses the Game View, or acquires/releases game input during Play.";
    OpParam action;
    action.name = "action";
    action.enumValues = {"focus", "acquire", "release"};
    control.params.push_back(std::move(action));
    control.exec = [](OpContext& context, const OpArgs& args) {
        auto& ctx = context.ctx;
        const auto action = args.GetString("action");
        if (action == "focus") {
            ctx.requests.Post(request::FocusGameViewport{});
        } else if (!ctx.playMode || ctx.playMode->IsInEditor()) {
            return OpResult::Err("PLAY_REQUIRED", "Game input can be operated during Play.");
        } else if (action == "acquire") {
            ctx.requests.Post(request::CaptureGameCursor{});
        } else if (action == "release") {
            ctx.requests.Cancel<request::CaptureGameCursor>();
            core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
        } else {
            return OpResult::Err("BAD_ARG", "action");
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(control));
}

/// @brief Map Editing Mode 中に Scene ビューポート上端へ重ねる半透明ツールバー。
/// @note ツール切替のたびに MapEditorPanel まで視線とマウスを往復しないよう、編集対象の上で
/// @note 持ち替えられるようにする。状態確認もここで完結させる。
bool DrawMapToolOverlay(EditorContext& ctx, const ImVec2& viewportMin)
{
    if (!ctx.mapEditingMode) {
        return false;
    }

    // 表示モードツールバー (上段 y+6) と重ならないよう 1 段下げる。
    const float rowY = viewportMin.y + 6.0f + ImGui::GetFrameHeight() + 6.0f;
    ImGui::SetCursorScreenPos({ viewportMin.x + 6.0f, rowY });
    ImGui::BeginGroup();

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 3.0f, 0.0f });
    ImVec4 overlaySurface = EditorTheme::Color(ThemeColor::SurfaceRaised);
    overlaySurface.w = 0.90f;

    for (const MapToolDef& def : kMapToolDefs) {
        const bool active = ctx.mapActiveTool == def.tool;
        ImGui::PushStyleColor(ImGuiCol_Button,
            active ? EditorTheme::Color(ThemeColor::Secondary)
                   : overlaySurface);
        char label[24];
        std::snprintf(label, sizeof(label), "%s %s", def.shortcut, def.label);
        if (ImGui::SmallButton(label)) {
            ActivateMapTool(ctx, def.tool);
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", def.tooltip);
        }
        ImGui::SameLine();
    }

    // 右側: 現在のサブモード / ブラシ径を常時表示する。
    if (ctx.terrainTool && IsTerrainMapTool(ctx.mapActiveTool)) {
        char info[64];
        std::snprintf(info, sizeof(info), "  %s  |  Brush %.1f",
                      ctx.terrainTool->StatusLabel().c_str(),
                      ctx.terrainTool->GetBrush().radius);
        ImGui::TextColored({ 0.95f, 0.85f, 0.4f, 1.0f }, "%s", info);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", ctx.mapActiveTool == EditorContext::MapTool::TerrainHole
                ? LOCT("Ctrl+drag: invert Cut / Fill   [ ]: brush size")
                : LOCT("Shift+drag: Smooth   Ctrl+drag: Lower   [ ]: brush size"));
        }
    }

    ImGui::PopStyleVar(2);
    ImGui::EndGroup();
    return ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
}

/// @brief Scene View フォーカス中の数字キー (1 からツールの数まで) で Map ツールを切り替える。
/// @note カメラブックマークと同じ 1-9 キーを使うため、Map Editing Mode 中だけツール切替を優先する。
/// @return true if a key consumed the input (呼び出し側はブックマーク処理をスキップする)
bool HandleMapToolHotkeys(EditorContext& ctx)
{
    if (!ctx.mapEditingMode) {
        return false;
    }
    if (ImGui::GetIO().WantTextInput) {
        return false;
    }
    // 定数 6 を持たない: ツールの増減で数字キーの本数だけ取り残されると kMapToolDefs の
    // 範囲外を読むため、割り当ては定義表から導出する。
    bool consumed = false;
    for (size_t i = 0; i < std::size(kMapToolDefs); ++i) {
        const ImGuiKey key = static_cast<ImGuiKey>(ImGuiKey_1 + static_cast<int>(i));
        if (ImGui::IsKeyPressed(key, false)) {
            ActivateMapTool(ctx, kMapToolDefs[i].tool);
            consumed = true;
        }
    }
    return consumed;
}

float GetGameViewportAspectRatio(EditorContext::GameViewportAspect aspect)
{
    const auto index = static_cast<size_t>(aspect);
    return index < GAME_VIEWPORT_ASPECT_OPTIONS.size() ? GAME_VIEWPORT_ASPECT_OPTIONS[index].ratio : 0.0f;
}

const char* GetGameViewportAspectLabel(EditorContext::GameViewportAspect aspect)
{
    const auto index = static_cast<size_t>(aspect);
    return index < GAME_VIEWPORT_ASPECT_OPTIONS.size() ? GAME_VIEWPORT_ASPECT_OPTIONS[index].label : "Free";
}

void DrawGameViewportAspectControl(EditorContext& ctx)
{
    if (ImGui::BeginCombo("##game_aspect", GetGameViewportAspectLabel(ctx.gameViewportAspect))) {
        constexpr EditorContext::GameViewportAspect kAspects[] = {
            EditorContext::GameViewportAspect::Free,
            EditorContext::GameViewportAspect::Ratio16x9,
            EditorContext::GameViewportAspect::Ratio4x3,
            EditorContext::GameViewportAspect::Ratio1x1,
            EditorContext::GameViewportAspect::Ratio9x16,
            EditorContext::GameViewportAspect::HD,
            EditorContext::GameViewportAspect::FullHD,
            EditorContext::GameViewportAspect::QHD,
            EditorContext::GameViewportAspect::UHD4K,
            EditorContext::GameViewportAspect::WXGA,
            EditorContext::GameViewportAspect::WUXGA,
            EditorContext::GameViewportAspect::iPhonePortrait,
            EditorContext::GameViewportAspect::iPhoneLandscape
        };
        for (EditorContext::GameViewportAspect aspect : kAspects) {
            const bool selected = ctx.gameViewportAspect == aspect;
            if (ImGui::Selectable(GetGameViewportAspectLabel(aspect), selected)) {
                OpArgs args;
                args.Set("aspect", std::string(GAME_VIEWPORT_ASPECT_OPTIONS[static_cast<size_t>(aspect)].key));
                RunOperator(ctx, "viewport.game.configure", args);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
}

const char* GetPlayFocusModeLabel(EditorContext::PlayFocusMode mode)
{
    switch (mode) {
    case EditorContext::PlayFocusMode::Focused:
        return LOCT("Play Focused");
    case EditorContext::PlayFocusMode::Maximized:
        return LOCT("Play Maximized");
    case EditorContext::PlayFocusMode::Unfocused:
        return LOCT("Play Unfocused");
    default:
        return LOCT("Play Maximized");
    }
}

const char* GetPlayCursorOverrideLabel(EditorContext::PlayCursorOverride mode)
{
    return mode == EditorContext::PlayCursorOverride::Free ? LOCT("Cursor: Free")
                                                           : LOCT("Cursor: Game");
}

/// @brief Play 中のカーソルを取り上げさせない口。スクリプトの要求そのものは書き換えず、
/// @brief «OS へ効かせるか» だけを止める。エディター再起動で Game へ戻るので、デバッグのために
/// @brief 外したまま忘れても配布ビルドには影響しない。
void DrawPlayCursorOverrideControl(EditorContext& ctx)
{
    if (ImGui::BeginCombo("##play_cursor_override",
                          GetPlayCursorOverrideLabel(ctx.playCursorOverride))) {
        constexpr EditorContext::PlayCursorOverride kModes[] = {
            EditorContext::PlayCursorOverride::Game,
            EditorContext::PlayCursorOverride::Free
        };
        for (EditorContext::PlayCursorOverride mode : kModes) {
            const bool selected = ctx.playCursorOverride == mode;
            if (ImGui::Selectable(GetPlayCursorOverrideLabel(mode), selected)) {
                OpArgs args;
                args.Set("cursorOverride", std::string(mode == EditorContext::PlayCursorOverride::Free ? "free" : "game"));
                RunOperator(ctx, "viewport.game.configure", args);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s", LOCT("Game: apply the requested cursor visibility and movement policy.\n"
                          "Free: cursor only; visible and unrestricted. Game input ownership is independent.\n"
                          "This temporary override is not saved."));
}

/// @brief Game View の隅に出すカーソル状態のオーバーレイ。
/// @note 拘束と非表示は «画面から消える» 形でしか現れず、思ったとおりに効いていないときに
    /// @note «誰が何を要求しているのか» を見る場所が無かった。要求はスタックで上から順に並べる。
void DrawCursorOverlay(EditorContext& ctx, const ImVec2& viewportMin, const ImVec2& size)
{
    const auto state = core::Cursor::GetState();
    const auto& policy = state.effective;
    const bool capturing = policy.CapturesCursor();
    const bool released = state.inputOwner == core::CursorInputOwner::HOST;

    char label[96];
    if (released) {
        std::snprintf(label, sizeof(label), LOCT("Input: Host  |  Click to acquire"));
    } else if (capturing) {
        std::snprintf(label, sizeof(label), LOCT("Input: Game  |  %s%s  |  Shift+F1"),
                      core::ToString(policy.lockMode), policy.visible ? "" : " + Hidden");
    } else {
        std::snprintf(label, sizeof(label), LOCT("Input: Game  |  %s, %s  |  Shift+F1"),
                      core::ToString(policy.lockMode), policy.visible ? "Visible" : "Hidden");
    }

    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImVec4 surface = EditorTheme::Color(ThemeColor::SurfaceRaised);
    surface.w = 0.90f;
    ImGui::PushStyleColor(ImGuiCol_Button, released ? ImVec4{ 0.65f, 0.45f, 0.10f, 0.92f }
                                                    : surface);

    ImGui::SetCursorScreenPos({ viewportMin.x + 6.0f, viewportMin.y + size.y - 28.0f });
    if (ImGui::SmallButton(label)) {
        ImGui::OpenPopup("##cursor_overlay_popup");
    }
    const bool badgeHovered = ImGui::IsItemHovered();
    ImGui::PopStyleColor();

    if (badgeHovered) {
        ImGui::SetTooltip(LOCT("Click to open \"who is currently requesting the cursor\""));
    }

    if (ImGui::BeginPopup("##cursor_overlay_popup")) {
        ImGui::Text(LOCT("Input owner: %s"), core::ToString(state.inputOwner));
        ImGui::Text(LOCT("Requested: %s, %s"), core::ToString(state.requested.lockMode),
                    state.requested.visible ? LOCT("Cursor shown") : LOCT("Cursor hidden"));
        ImGui::Text(LOCT("Effective: %s, %s"), core::ToString(state.effective.lockMode),
                    state.effective.visible ? LOCT("Cursor shown") : LOCT("Cursor hidden"));
        ImGui::Text(LOCT("OS focus: %s"), state.windowActive ? LOCT("Has focus") : LOCT("No focus"));
        widgets::TextWrapped(LOCT("Reason: %s"), core::ToString(state.suspendedReason));
        ImGui::TextDisabled("%s", LOCT("Shift+F1: release game input. Click Game View: acquire (click consumed)."));
        ImGui::Separator();
        ImGui::TextUnformatted(LOCT("Cursor requests"));

        const std::size_t count = core::Cursor::GetRequestCount();
        if (count == 0) {
            ImGui::TextDisabled(LOCT("No request (base: %s%s)"),
                                core::ToString(core::Cursor::GetBasePolicy().lockMode),
                                core::Cursor::GetBasePolicy().visible ? "" : LOCT(" + Hidden"));
        }
        for (std::size_t i = 0; i < count; ++i) {
            core::CursorRequestInfo info{};
            if (!core::Cursor::GetRequest(i, info)) {
                break;
            }
            if (info.active) {
                ImGui::Bullet();
            } else {
                ImGui::Indent(ImGui::GetStyle().IndentSpacing * 0.5f);
            }
            ImGui::Text("%-3d %-16s %s%s", info.priority,
                        info.label[0] ? info.label : LOCT("(unnamed)"),
                        core::ToString(info.policy.lockMode),
                        info.policy.visible ? "" : LOCT(" + Hidden"));
            if (!info.active) {
                ImGui::Unindent(ImGui::GetStyle().IndentSpacing * 0.5f);
            }
        }

        ImGui::Separator();
        ImGui::SetNextItemWidth(140.0f);
        DrawPlayCursorOverrideControl(ctx);
        if (released && ImGui::MenuItem(LOC("Acquire game input"))) {
            ctx.requests.Post(request::CaptureGameCursor{});
        }
        if (!released && ImGui::MenuItem(LOC("Release game input"))) {
            core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();

    // 解放中は «ここを押せば戻る» を絵でも示す。枠はボタンの当たり判定を邪魔しない。
    if (released) {
        ImGui::GetWindowDrawList()->AddRect(
            viewportMin, { viewportMin.x + size.x, viewportMin.y + size.y },
            IM_COL32(210, 150, 40, 180), 0.0f, 0, 2.0f);
    }
}

void DrawGameViewportToolbar(EditorContext& ctx)
{
    // Game View は Play 確認の中心なので、フォーカス操作を Viewport 直上へ置く。
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 4.0f, 0.0f });

    ImGui::SetNextItemWidth(96.0f);
    DrawGameViewportAspectControl(ctx);

    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Focus"))) {
        OpArgs args;
        args.Set("action", std::string("focus"));
        RunOperator(ctx, "viewport.game.input_control", args);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Focus Game View"));
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(ctx.gameViewportMaximized ? LOC("Restore") : LOC("Maximize"))) {
        OpArgs args;
        args.Set("layout", std::string(ctx.gameViewportMaximized ? "normal" : "maximized"));
        RunOperator(ctx, "viewport.game.configure", args);
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(148.0f);
    const bool standaloneSelected = ctx.playExecutionMode == PlayExecutionMode::STANDALONE;
    const bool playActive = (ctx.playMode && !ctx.playMode->IsInEditor())
        || (ctx.standalonePlay && ctx.standalonePlay->IsActive());
    ImGui::BeginDisabled(playActive);
    if (ImGui::BeginCombo("##play_focus_mode", standaloneSelected ? LOCT("Standalone Game") : GetPlayFocusModeLabel(ctx.playFocusMode))) {
        constexpr EditorContext::PlayFocusMode kModes[] = {
            EditorContext::PlayFocusMode::Focused,
            EditorContext::PlayFocusMode::Maximized,
            EditorContext::PlayFocusMode::Unfocused
        };
        for (EditorContext::PlayFocusMode mode : kModes) {
            const bool selected = !standaloneSelected && ctx.playFocusMode == mode;
            if (ImGui::Selectable(GetPlayFocusModeLabel(mode), selected)) {
                OpArgs args;
                args.Set("playFocusMode", std::string(PLAY_FOCUS_KEYS[static_cast<size_t>(mode)]));
                args.Set("executionMode", std::string("inEditor"));
                RunOperator(ctx, "viewport.game.configure", args);
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::Separator();
        if (ImGui::Selectable(LOC("Standalone Game"), standaloneSelected)) {
            OpArgs args;
            args.Set("executionMode", std::string("standalone"));
            RunOperator(ctx, "viewport.game.configure", args);
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s", LOCT("Focused / Maximized / Unfocused: Play in the Editor Game View.\n"
                          "Standalone Game: run the current saved scene in a separate process.\n"
                          "Unsaved changes require Save and Start confirmation. Stop controls only this session."));

    ImGui::PopStyleVar(2);
}

ImVec2 FitSizeToAspect(ImVec2 size, float aspect)
{
    if (aspect <= 0.0f) {
        return size;
    }
    const float availableAspect = size.x / size.y;
    if (availableAspect > aspect) {
        size.x = size.y * aspect;
    } else {
        size.y = size.x / aspect;
    }
    return size;
}

void DrawViewModeControls(EditorContext& ctx, const ImVec4& overlaySurface)
{
    struct ModeEntry {
        const char*        label;
        const char*        tooltip;
        const char*        mode;
    };
    static constexpr ModeEntry kModes[] = {
        { "Lit",    "Lit \xe2\x80\x94 full lighting",                   "lit" },
        { "Unlit",  "Unlit \xe2\x80\x94 no lighting",                  "unlit" },
        { "Wireframe Lit", "Wireframe Lit \xe2\x80\x94 wireframe + lighting", "wireframe_lit" },
        { "Wireframe",     "Wireframe Unlit \xe2\x80\x94 wireframe only",     "wireframe_unlit" },
        { "Ray T",  "Ray Hit Distance",                               "ray_hit_distance" },
        { "Ray N",  "Ray Geometric Normal",                           "ray_geometric_normal" },
        { "Ray ID", "Ray Instance ID",                                "ray_instance_id" },
    };

    const auto* modeOperator = ctx.operators ? ctx.operators->Find("render.set_view_mode") : nullptr;

    const auto availableMode = [](const ModeEntry& entry) {
        return !std::string_view(entry.mode).starts_with("ray_") || core::DeveloperMode::IsEnabled();
    };
    const auto isActive = [&](const OpArgs& args) {
        if (!modeOperator || !modeOperator->checked || !ctx.undoStack) {
            return false;
        }
        return modeOperator->checked(OpContext{ ctx, *ctx.undoStack }, args);
    };

    float modesWidth = 0.0f;
    const ModeEntry* current = &kModes[0];
    for (const auto& entry : kModes) {
        if (!availableMode(entry)) {
            continue;
        }
        modesWidth += ImGui::CalcTextSize(LOCT(entry.label)).x + ImGui::GetStyle().FramePadding.x * 2.0f
                    + ImGui::GetStyle().ItemSpacing.x;
        OpArgs args;
        args.Set("mode", std::string(entry.mode));
        if (isActive(args)) {
            current = &entry;
        }
    }
    const bool compact = ImGui::GetContentRegionAvail().x < modesWidth + ImGui::GetFontSize() * 14.0f;
    if (compact) {
        const std::string text = std::string(LOCT(current->label)) + " ▾###viewModePicker";
        if (ImGui::SmallButton(text.c_str())) {
            ImGui::OpenPopup("##viewModes");
        }
        if (ImGui::BeginPopup("##viewModes")) {
            for (const auto& entry : kModes) {
                if (!availableMode(entry)) {
                    continue;
                }
                OpArgs args;
                args.Set("mode", std::string(entry.mode));
                if (ImGui::MenuItem(LOC(entry.label), nullptr, &entry == current,
                        CanInvokeOperator(ctx, "render.set_view_mode", args))) {
                    RunOperator(ctx, "render.set_view_mode", args);
                }
            }
            ImGui::EndPopup();
        }
        ImGui::SameLine();
    } else {
        for (const auto& entry : kModes) {
            if (!availableMode(entry)) {
                continue;
            }
            OpArgs args;
            args.Set("mode", std::string(entry.mode));
            ImGui::PushStyleColor(ImGuiCol_Button, &entry == current
                ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive) : overlaySurface);
            ImGui::BeginDisabled(!CanInvokeOperator(ctx, "render.set_view_mode", args));
            if (ImGui::SmallButton(LOC(entry.label))) {
                RunOperator(ctx, "render.set_view_mode", args);
            }
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("%s", LOCT(entry.tooltip));
            }
            ImGui::SameLine();
        }
    }

    DrawOverlayMenu(ctx, overlaySurface);
}

bool DrawViewModeToolbar(EditorContext& ctx, const ImVec2& viewportMin, bool temporary)
{
    ImGui::SetCursorScreenPos({ viewportMin.x + 6.0f, viewportMin.y + 6.0f });
    ImGui::BeginGroup();
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 3.0f, 0.0f });
    ImVec4 overlaySurface = EditorTheme::Color(ThemeColor::SurfaceRaised);
    overlaySurface.w = 0.90f;

    if (temporary) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(LOCT("Play only"));
    } else {
        DrawViewModeControls(ctx, overlaySurface);
    }

    // Gizmo / Snap クイックトグル
    // Gizmo Mode/Space・Snap の切替は従来ホットキーかメニュー依存だった。シーンビュー上に
    // 置くことで視線移動ゼロでモード切替できる。
    ImGui::SameLine(0.0f, 10.0f);
    if (ImGui::GetContentRegionAvail().x < ImGui::GetFontSize() * 14.0f) {
        ImGui::NewLine();
    }
    const auto gizmoBtn = [&](const char* label, EditorContext::GizmoMode mode, const char* tip) {
        const bool active = ctx.gizmoMode == mode;
        ImGui::PushStyleColor(ImGuiCol_Button,
            active ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
                   : overlaySurface);
        if (ImGui::SmallButton(label)) {
            ctx.gizmoMode = mode;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tip);
        }
        ImGui::SameLine();
    };
    // 記号が使えるときは絵にする。3 つ並ぶ切替は形の違いの方が速く読め、
        // 幅も詰まって «絵を見る» 面積が残る。読めない環境では従来の短い語へ落ちる。
    gizmoBtn(icons::Or(icons::kMove,   "Move"),  EditorContext::GizmoMode::Translate, LOCT("Translate gizmo"));
    gizmoBtn(icons::Or(icons::kRotate, "Rot"),   EditorContext::GizmoMode::Rotate,    LOCT("Rotate gizmo"));
    gizmoBtn(icons::Or(icons::kScale,  "Scale"), EditorContext::GizmoMode::Scale,     LOCT("Scale gizmo"));

    {
        const bool world = ctx.gizmoSpace == EditorContext::GizmoSpace::World;
        ImGui::PushStyleColor(ImGuiCol_Button, overlaySurface);
        if (ImGui::SmallButton(world ? "World" : "Local"))
            ctx.gizmoSpace = world ? EditorContext::GizmoSpace::Local
                                   : EditorContext::GizmoSpace::World;
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(LOCT("Gizmo space: %s (Q to toggle)"), world ? "World" : "Local");
        }
        ImGui::SameLine();
    }
    {
        // Pivot / Center トグル。
        const bool pivot = ctx.gizmoPivot == EditorContext::GizmoPivot::Pivot;
        ImGui::PushStyleColor(ImGuiCol_Button, overlaySurface);
        if (ImGui::SmallButton(pivot ? LOC("Pivot") : LOC("Center")))
            ctx.gizmoPivot = pivot ? EditorContext::GizmoPivot::Center
                                   : EditorContext::GizmoPivot::Pivot;
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(pivot
                ? LOCT("Pivot: gizmo sits on the active object's origin (Z to toggle)")
                : LOCT("Center: gizmo sits at the center of the whole selection (Z to toggle)"));
        ImGui::SameLine();
    }
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ctx.snapEnabled
            ? EditorTheme::Color(ThemeColor::AccentActive)
            : overlaySurface);
        if (ImGui::SmallButton(icons::Or(icons::kSnapGrid, "Snap"))) {
            ctx.snapEnabled = !ctx.snapEnabled;
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Toggle gizmo snapping (also in the status bar)"));
        }
    }

    ImGui::PopStyleVar(2);
    ImGui::EndGroup();
    return ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
}


ViewportPanel::ViewportPanel(Kind kind)
    : m_kind(kind)
    , m_windowName(kind == Kind::Scene ? "Scene" : (kind == Kind::Game ? "Game" : "UI"))
{
}

void ViewportPanel::OnBeforeBegin(EditorContext& ctx)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0.0f, 0.0f });
    // ゲームが Locked でカーソルを握っている間は拘束範囲が窓を追う (EditorApp::
        // UpdatePlayCursorControls) ため、この間に窓を動かす/広げると両者が互いを追いかけて
        // 増幅し画面外まで飛ぶ。握られている間だけ矩形を固定する (Escape で解放すれば掴める)。
    m_pinWindowRect = m_kind == Kind::Game
        && ctx.playMode != nullptr && !ctx.playMode->IsInEditor()
        && !core::Cursor::IsSuppressed()
        && core::Cursor::GetEffectivePolicy().CapturesCursor();
    if (m_kind == Kind::Game && ctx.requests.Has<request::FocusGameViewport>() && core::Cursor::IsPhysicalInputAllowed()) {
        ImGui::SetNextWindowFocus();
    }
}

ImGuiWindowFlags ViewportPanel::GetWindowFlags() const
{
    ImGuiWindowFlags flags = m_pinWindowRect ? (ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize)
                                           : ImGuiWindowFlags_None;
    if (m_kind == Kind::Game && !core::Cursor::IsPhysicalInputAllowed()) {
        flags |= ImGuiWindowFlags_NoFocusOnAppearing;
    }
    return flags;
}

void ViewportPanel::OnAfterBegin(EditorContext& ctx)
{
    if (m_kind == Kind::Game) {
        ctx.requests.Cancel<request::FocusGameViewport>();
    }
    ImGui::PopStyleVar();
}

void ViewportPanel::CaptureStats()
{
    const auto& snapshot = renderer::LastRenderDebugSnapshot();
    const auto& view = snapshot.gpuCurrentView;
    if (!resources || !hdrRT.IsValid() || view.outputId != hdrRT.id || view.outputGeneration != hdrRT.gen
        || view.applicationFrameSerial != resources->Lifetime().FrameStamp()) {
        m_statsFrame.reset();
        return;
    }

    m_renderStats = snapshot.renderStats;
    m_gpuStats = snapshot.gpuProfiler;
    m_statsFrame = view.applicationFrameSerial;
}

void ViewportPanel::OnRenderContent(EditorContext& ctx)
{
    const bool isSceneView = m_kind == Kind::Scene;
    const bool isGameView = m_kind == Kind::Game;
    const bool isUIView = m_kind == Kind::UI;
    if (isGameView) {
        DrawGameViewportToolbar(ctx);
    }

    ImVec2 size = ImGui::GetContentRegionAvail();
    if (size.x < 1.0f) {
        size.x = 1.0f;
    }
    if (size.y < 1.0f) {
        size.y = 1.0f;
    }

    if (isGameView || isUIView) {
        // UI Viewport は Game View の完成済み RT を共有するため表示枠も同じ比率にする。
                // Canvas 比率で引き伸ばすと背景とクリック座標が Game 出力からずれる。
        const float viewportAspect = GetGameViewportAspectRatio(ctx.gameViewportAspect);
        size = FitSizeToAspect(size, viewportAspect);
        if (size.x < 1.0f) {
            size.x = 1.0f;
        }
        if (size.y < 1.0f) {
            size.y = 1.0f;
        }
    }

    if (isSceneView) {
        ctx.viewportWidth = size.x;
        ctx.viewportHeight = size.y;
        ctx.viewportFocused = ImGui::IsWindowFocused();
        ctx.sceneViewportHovered = ImGui::IsWindowHovered();
    } else if (isGameView) {
        ctx.gameViewportWidth = size.x;
        ctx.gameViewportHeight = size.y;
        ctx.gameViewportFocused = ImGui::IsWindowFocused();
    } else if (isUIView) {
        ctx.uiViewportWidth = size.x;
        ctx.uiViewportHeight = size.y;
        ctx.uiViewportFocused = ImGui::IsWindowFocused();
    }

    ImVec2 viewportMin = ImGui::GetCursorScreenPos();
    if (isGameView || isUIView) {
        const ImVec2 available = ImGui::GetContentRegionAvail();
        viewportMin.x += (std::max)(0.0f, (available.x - size.x) * 0.5f);
        viewportMin.y += (std::max)(0.0f, (available.y - size.y) * 0.5f);
        if (isGameView) {
            ctx.gameViewportOriginX = viewportMin.x;
            ctx.gameViewportOriginY = viewportMin.y;
            ctx.gameViewportRectValid = true;
        } else {
            ctx.uiViewportOriginX = viewportMin.x;
            ctx.uiViewportOriginY = viewportMin.y;
        }
    }
    ImVec2 viewportMax = { viewportMin.x + size.x, viewportMin.y + size.y };
    bool viewportHovered = ImGui::IsMouseHoveringRect(viewportMin, viewportMax);
    // GetImTextureID は RT が生きていても «描画側の枠が尽きた» ときに nullptr を返す。
            // そのまま AddImage へ渡すと DX12 では無効なディスクリプタテーブルを束縛してしまう。
    void* rawTexID = (hdrRT.IsValid() && ctx.imguiRenderer && resources)
        ? ctx.imguiRenderer->GetImTextureID(hdrRT, *resources, 0)
        : nullptr;
    if (rawTexID) {
        ImGui::GetWindowDrawList()->AddImage(
            std::bit_cast<ImTextureID>(rawTexID), viewportMin, viewportMax);
    } else {
        ImVec2 cursor = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(
            cursor, { cursor.x + size.x, cursor.y + size.y }, IM_COL32(30, 30, 30, 255));
        ImGui::SetCursorScreenPos({ cursor.x + size.x * 0.5f - 60.0f, cursor.y + size.y * 0.5f - 7.0f });
        ImGui::TextDisabled(hdrRT.IsValid() ? LOCT("Render Target Unavailable") : LOCT("No Render Target"));
    }

    const bool inPlayOrPause = ctx.playMode && !ctx.playMode->IsInEditor();
    const bool playSceneGizmo = isSceneView && inPlayOrPause
        && ctx.playMode->CanEditTemporaryScene(ctx.activeScene);

    if (isUIView && !inPlayOrPause) {
        DrawCanvasEditorGuides(ctx, viewportMin, size);
    }

    // 仮適用したまま Scene View のドロップ処理を通らなくなった場合 (Play 開始・
        // パネル種別の切り替え等) の保険。ドラッグ自体が終わっていれば必ず巻き戻す。
    if (m_materialDrag.applied && (!isSceneView || inPlayOrPause || !ImGui::IsDragDropActive())) {
        CancelMaterialDragPreview(ctx, m_materialDrag);
    }

    if (isSceneView && !inPlayOrPause) {
        const ImGuiID viewportDropId = ImGui::GetID("##scene_view_prefab_drop_target");
        // ドラッグ中の .mat を「カーソル下へ仮適用 → 外れたら戻す → リリースで確定」
        // という Unity と同じ挙動にするため、AcceptBeforeDelivery で配送前の状態も受け取る。
        bool materialDragHandled = false;
        if (ImGui::BeginDragDropTargetCustom(ImRect(viewportMin, viewportMax), viewportDropId)) {
            const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(
                "ASSET_PATH", ImGuiDragDropFlags_AcceptBeforeDelivery);
            std::string assetPath;
            if (ReadAssetPayload(payload, assetPath)) {
                const std::string ext =
                    util::StringUtils::ToLower(util::path_util::GetExtension(assetPath));
                if (asset::ClassifyAssetExtension(ext) == asset::AssetKind::Material) {
                    materialDragHandled = true;
                    // 仮適用 → (リリース) → 確定。ビューポート外から入ってきて
                // 1 フレーム目でリリースされた場合も取りこぼさないよう、
                // 配送フレームでも未適用なら先に仮適用してから確定する。
                    if (!payload->IsDelivery() || !m_materialDrag.applied) {
                        UpdateMaterialDragPreview(ctx, m_materialDrag, assetPath, viewportMin);
                    }
                    if (payload->IsDelivery() && CommitMaterialDragPreview(ctx, m_materialDrag)) {
                        if (ctx.markSceneDirty) {
                            ctx.markSceneDirty();
                        }
                    }
                } else if (payload->IsDelivery()) {
                    // 複数選択を運んでいれば全部置く。1 件ずつ選択を置き換えるので、置いたものを集めて選び直す。
                    std::vector<scene::EntityID> placed;
                    for (const std::string& path : dragdrop::DraggedAssetPaths(assetPath)) {
                        if (!InstantiateAssetAtViewport(ctx, path, viewportMin)) {
                            continue;
                        }
                        placed.insert(placed.end(), ctx.selectedEntities.begin(), ctx.selectedEntities.end());
                    }
                    if (!placed.empty()) {
                        SelectEntities(ctx, std::move(placed));
                        if (ctx.markSceneDirty) {
                            ctx.markSceneDirty();
                        }
                    }
                }
            }
            ImGui::EndDragDropTarget();
        }
        // ビューポート外へ出た / ドラッグがキャンセルされたフレームで仮適用を巻き戻す。
        if (!materialDragHandled && m_materialDrag.applied) {
            CancelMaterialDragPreview(ctx, m_materialDrag);
        }
    }

    // Overlayは同frameのmouse位置を先に取得し、点の背後クリックと二重に処理しない。
    // 別draw channelへ描き、先に入力を取得しても表示は点/曲線の上に保つ。
    auto* viewportDrawList = ImGui::GetWindowDrawList();
    m_controlPointLayers.Split(viewportDrawList, 2);
    m_controlPointLayers.SetCurrentChannel(viewportDrawList, 1);
    bool overlayHovered = false;
    if (isSceneView && (!inPlayOrPause || playSceneGizmo)) {
        overlayHovered = DrawViewModeToolbar(ctx, viewportMin, playSceneGizmo);
    }
    if (isSceneView && !inPlayOrPause) {
        overlayHovered = DrawMapToolOverlay(ctx, viewportMin) || overlayHovered;
        DrawOrientationGizmo(ctx, viewportMin, size);
        const ImVec2 bookmarksMin{viewportMin.x + size.x - 186.0f, viewportMin.y + 134.0f};
        overlayHovered = overlayHovered || ImGui::IsMouseHoveringRect(bookmarksMin, {bookmarksMin.x + 178.0f, bookmarksMin.y + 18.0f});
    }
    if (isSceneView) {
        const bool clothHud = DrawClothPinBrush(ctx, m_clothPinBrush, viewportMin, size,
            viewportHovered && !overlayHovered && !IsOrientationGizmoHovered(), !inPlayOrPause);
        overlayHovered = overlayHovered || clothHud;
        const bool fiberHud = DrawFiberPaintTool(ctx, m_fiberPaintTool, viewportMin, size,
            viewportHovered && !overlayHovered && !IsOrientationGizmoHovered(), !inPlayOrPause);
        overlayHovered = overlayHovered || fiberHud;
        if (ctx.clothPinPainting || ctx.fiberPainting) {
            m_rectSelecting = false;
        }
    }
    const bool anyToolActive = ctx.clothPinPainting || ctx.fiberPainting || (ctx.terrainTool && ctx.terrainTool->IsActive());
    bool waveWantsMouse = false;
    if (isSceneView) {
        const bool pointOverlayBlocked = overlayHovered || anyToolActive || IsOrientationGizmoHovered()
            || IsOrientationGizmoActive() || ImGui::IsDragDropActive();
        if (inPlayOrPause || anyToolActive) {
            m_waterHeadingDrag = {};
        } else waveWantsMouse = DrawWaterHeadingEditor(ctx, m_waterHeadingDrag, viewportMin, size,
            viewportHovered && !pointOverlayBlocked && !m_prevGizmoUsing && !ImGui::GetIO().KeyAlt);
        overlayHovered = DrawControlPointOverlay(ctx, viewportMin, size,
            !inPlayOrPause, pointOverlayBlocked || waveWantsMouse) || overlayHovered || waveWantsMouse;
    }
    m_controlPointLayers.SetCurrentChannel(viewportDrawList, 0);
    const bool targetPointTransformMode = HasTargetPointSelection(ctx)
        && ctx.gizmoMode != EditorContext::GizmoMode::Translate;
    bool transformGizmoDrawnBeforePoints = false;
    // 優先して描く制御点のギズモも、他のツールが入力を使っていればドラッグを開始しない。
    const auto canStartTargetPointTransform = [&] {
        return !overlayHovered && !anyToolActive && !IsOrientationGizmoHovered()
            && !IsOrientationGizmoActive() && !ImGui::IsDragDropActive();
    };
    if (isSceneView && !inPlayOrPause && targetPointTransformMode
        && (canStartTargetPointTransform() || m_prevGizmoUsing)) {
        DrawGizmo(ctx, viewportMin, size, m_lastGizmoOp, m_lastGizmoMode, m_prevGizmoOver, m_prevGizmoUsing);
        transformGizmoDrawnBeforePoints = true;
    }
    const bool pointWantsMouse = m_controlPoints.Update(ctx, viewportMin, size,
        isSceneView && !inPlayOrPause,
        anyToolActive || overlayHovered || IsOrientationGizmoHovered() || IsOrientationGizmoActive() || ImGui::IsDragDropActive(),
        viewportHovered);
    const bool altHeld = ImGui::GetIO().KeyAlt;
    bool playGizmoWantsMouse = false;
    if (playSceneGizmo) {
        DrawSceneIcons(ctx, viewportMin, size);
        if (m_prevGizmoUsing || (!altHeld && !overlayHovered && !ImGui::IsDragDropActive())) {
            DrawGizmo(ctx, viewportMin, size, m_lastGizmoOp, m_lastGizmoMode, m_prevGizmoOver, m_prevGizmoUsing);
            playGizmoWantsMouse = m_prevGizmoUsing || m_prevGizmoOver;
        }
    }
    const bool gizmoWantsMouse = inPlayOrPause ? playGizmoWantsMouse
        : pointWantsMouse || waveWantsMouse || ImGuizmo::IsUsing() || ImGuizmo::IsOver()
            || IsOrientationGizmoHovered() || IsOrientationGizmoActive();
    // 頂点スナップ (V ドラッグ) / 面スナップ (Ctrl+Shift ドラッグ)。同じ左ドラッグを使うため、
        // 選択・矩形選択・ギズモより先に処理して「掴んでいる」間は他の解釈をさせない。
    const bool snapping = (isSceneView && !inPlayOrPause && !ctx.clothPinPainting && !ctx.fiberPainting
        && !pointWantsMouse && !waveWantsMouse && !HasTargetPointSelection(ctx))
                        ? HandleViewportSnapping(ctx, viewportMin, size)
                        : false;

    // Alt+左ドラッグはカメラオービットに割り当てられているため、選択操作から除外する
    const bool canSelect = isSceneView && (!inPlayOrPause || playSceneGizmo)
        && !snapping && !ctx.clothPinPainting && !ctx.fiberPainting;
    const bool canClickScene = viewportHovered && (!inPlayOrPause || ctx.sceneViewportHovered)
        && !altHeld && !gizmoWantsMouse && !overlayHovered;
    if (canSelect && canClickScene &&
        ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        PickEntity(ctx, viewportMin);
    }

    // 矩形 (ドラッグ) 選択
    // 複数オブジェクトをまとめて動かす作業は Unity の箱選択が前提。クリック位置から
        // しきい値以上ドラッグしたら矩形選択モードへ移行し、離した時点で矩形内の GO を選択する。
    if (canSelect) {
        // px: クリックと区別するしきい値
        constexpr float kDragThreshold = 5.0f;

        if (canClickScene && !anyToolActive && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
            m_rectSelecting = true;
            m_rectStart = ImGui::GetMousePos();
        }

        if (m_rectSelecting && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            const ImVec2 cur = ImGui::GetMousePos();
            const float dx = cur.x - m_rectStart.x;
            const float dy = cur.y - m_rectStart.y;
            if (dx * dx + dy * dy > kDragThreshold * kDragThreshold) {
                const ImVec2 rMin = { (std::min)(m_rectStart.x, cur.x), (std::min)(m_rectStart.y, cur.y) };
                const ImVec2 rMax = { (std::max)(m_rectStart.x, cur.x), (std::max)(m_rectStart.y, cur.y) };
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(rMin, rMax, IM_COL32(100, 180, 255, 30));
                dl->AddRect(rMin, rMax, IM_COL32(100, 180, 255, 200), 0.0f, 0, 1.5f);
            }
        }

        if (m_rectSelecting && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            const ImVec2 cur = ImGui::GetMousePos();
            const float dx = cur.x - m_rectStart.x;
            const float dy = cur.y - m_rectStart.y;
            if (dx * dx + dy * dy > kDragThreshold * kDragThreshold) {
                RectSelectEntities(ctx, viewportMin, size, m_rectStart, cur);
            }
            m_rectSelecting = false;
        }

        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            m_rectSelecting = false;
        }
    } else {
        m_rectSelecting = false;
    }

    if (isGameView && inPlayOrPause) {
        // 「解放中にゲーム画面をクリックしたら捕獲へ戻す」入口。オーバーレイより先に判定
                // しないと、バッジやポップアップの上のクリックまで拾い «見ようとしただけで取られる»。
        if (viewportHovered && !core::Cursor::IsGameInputOwned() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)
            && !ImGui::IsAnyItemHovered()
            && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
            ctx.requests.Post(request::CaptureGameCursor{});
        }

        DrawCursorOverlay(ctx, viewportMin, size);
    }

    if (isSceneView && !inPlayOrPause) {
        DrawSceneIcons(ctx, viewportMin, size);
        if (m_worldAuthoring) {
            m_worldAuthoring->DrawSceneDebug(ctx, viewportMin, size);
        }
        // スナップドラッグ中はギズモを出さない。同じ左ドラッグを ImGuizmo が掴むと
        // 吸着とギズモ移動が同時に走って挙動が二重になる。
        const bool targetPointSelection = HasTargetPointSelection(ctx);
        const bool transformGizmoMode = ctx.gizmoMode != EditorContext::GizmoMode::Translate;
        const bool continueTransformGizmo = m_prevGizmoUsing;
        const bool targetTransformInputAvailable = !targetPointSelection || !transformGizmoMode
            || canStartTargetPointTransform();
        const bool toolsAllowTransform = !snapping && !ctx.clothPinPainting && !ctx.fiberPainting
            && !pointWantsMouse && !waveWantsMouse;
        const bool showNewTransformGizmo = toolsAllowTransform
            && (!targetPointSelection || transformGizmoMode) && targetTransformInputAvailable;
        if (!transformGizmoDrawnBeforePoints && (continueTransformGizmo || showNewTransformGizmo)) {
            DrawGizmo(ctx, viewportMin, size, m_lastGizmoOp, m_lastGizmoMode, m_prevGizmoOver, m_prevGizmoUsing);
        }

        // スナップモードのヒント (修飾キーを押している間だけ)
        // モーメンタリ操作は「今その状態に入っている」ことが画面で分からないと使われない。
            // 押した瞬間に何が起きるかを一行で出す。
        if (ctx.vertexSnapActive || ctx.surfaceSnapActive) {
            const char* hint = ctx.vertexSnapActive
                ? LOCT("Vertex Snap — drag to snap a vertex onto another mesh's vertex")
                : LOCT("Surface Snap — drag to place the selection on the surface under the cursor");
            const ImVec2 textSize = ImGui::CalcTextSize(hint);
            const ImVec2 pos = { viewportMin.x + (size.x - textSize.x) * 0.5f,
                                 viewportMin.y + size.y - textSize.y - 28.0f };
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled({ pos.x - 8.0f, pos.y - 4.0f },
                              { pos.x + textSize.x + 8.0f, pos.y + textSize.y + 4.0f },
                              IM_COL32(20, 20, 20, 200), 4.0f);
            dl->AddText(pos, IM_COL32(255, 225, 120, 255), hint);
        }

        // Snap インジケーター (ツールバー右隣、ON 時のみ)
        if (ctx.snapEnabled) {
            char snapBuf[32];
            if (ctx.gizmoMode == EditorContext::GizmoMode::Rotate) {
                std::snprintf(snapBuf, sizeof(snapBuf), " ROT %.1f\xc2\xb0 ", ctx.snapRot);
            } else if (ctx.gizmoMode == EditorContext::GizmoMode::Scale) {
                std::snprintf(snapBuf, sizeof(snapBuf), " SCL %.2f ", ctx.snapScale);
            } else {
                std::snprintf(snapBuf, sizeof(snapBuf), " POS %.2f ", ctx.snapPos);
            }
            const ImVec2 tsz = ImGui::CalcTextSize(snapBuf);
            const ImVec2 p   = { viewportMin.x + 6.0f, viewportMin.y + 6.0f +
                                  ImGui::GetFrameHeight() + 4.0f };
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled({ p.x - 2, p.y - 1 },
                              { p.x + tsz.x + 2, p.y + tsz.y + 1 },
                              IM_COL32(20, 80, 120, 200), 3.0f);
            dl->AddText(p, IM_COL32(100, 220, 255, 255), snapBuf);
        }

        // 射影インジケーター (平行投影のときだけ)
        // 正投影は «たまたま真横から見ているだけの遠近視点» と静止画では見分けが付かないため、
        // 寸法を信じてよい状態かどうかを明示する。
        if (IsEditorCameraOrthographic(ctx)) {
            const char*  label = " ORTHO ";
            const ImVec2 tsz   = ImGui::CalcTextSize(label);
            const float  y     = viewportMin.y + 6.0f + ImGui::GetFrameHeight() + 4.0f
                               + (ctx.snapEnabled ? tsz.y + 4.0f : 0.0f);
            const ImVec2 p     = { viewportMin.x + 6.0f, y };
            ImDrawList*  dl    = ImGui::GetWindowDrawList();
            dl->AddRectFilled({ p.x - 2, p.y - 1 },
                              { p.x + tsz.x + 2, p.y + tsz.y + 1 },
                              IM_COL32(90, 70, 20, 200), 3.0f);
            dl->AddText(p, IM_COL32(255, 210, 110, 255), label);
        }

        // カメラブックマーク HUD (オリエンテーションギズモ下)
        bool bookmarkRowHovered = false;
        {
            constexpr float kSlotSz  = 18.0f;
            constexpr float kSlotGap = 2.0f;
            // margin + gizmo + gap
            constexpr float kGizmoBottom = 8.0f + 120.0f + 6.0f;
            const float rowW = 9.0f * (kSlotSz + kSlotGap) - kSlotGap;
            const ImVec2 rowStart = {
                viewportMin.x + size.x - rowW - 8.0f,
                viewportMin.y + kGizmoBottom
            };
            ImDrawList* dl = ImGui::GetWindowDrawList();
            const bool shiftHeld = ImGui::IsKeyDown(ImGuiKey_LeftShift)
                                || ImGui::IsKeyDown(ImGuiKey_RightShift);
            for (int i = 0; i < 9; ++i) {
                const bool valid = ctx.cameraBookmarks[i].valid;
                const ImVec2 p = { rowStart.x + i * (kSlotSz + kSlotGap), rowStart.y };
                const ImVec2 pMax = { p.x + kSlotSz, p.y + kSlotSz };

                // DrawList の飾りだけだとクリックできない («押せそうで押せない» UI) ため、
            // マウスでも保存/呼び出しできるようにする。
                const bool hovered = ImGui::IsMouseHoveringRect(p, pMax);
                bookmarkRowHovered |= hovered;
                if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
                    auto& bm = ctx.cameraBookmarks[i];
                    if (shiftHeld && ctx.editorCamera) {
                        bm.position = ctx.editorCamera->m_position;
                        bm.rotation = ctx.editorCamera->m_rotation;
                        bm.valid    = true;
                    } else if (bm.valid) {
                        ctx.requests.Post(request::TeleportCamera{});
                        ctx.teleportPosition      = bm.position;
                        ctx.teleportRotation      = bm.rotation;
                    }
                }
                if (hovered)
                    ImGui::SetTooltip(shiftHeld
                        ? LOCT("Save camera bookmark %d (Shift+%d)")
                        : (valid ? LOCT("Go to camera bookmark %d (key %d)")
                                 : LOCT("Empty slot %d \xe2\x80\x94 Shift+click or Shift+%d to save")),
                        i + 1, i + 1);

                const ImU32 bg  = valid
                    ? (shiftHeld ? IM_COL32(200, 120, 30,  200) : IM_COL32(60, 160, 60, 200))
                    : (shiftHeld ? IM_COL32(120, 60,  10,  140) : IM_COL32(25, 25,  25, 140));
                const ImU32 txt = valid ? IM_COL32(220, 255, 220, 255) : IM_COL32(120, 120, 120, 200);
                dl->AddRectFilled(p, pMax, bg, 3.0f);
                dl->AddRect(p, pMax,
                            hovered ? IM_COL32(200, 200, 200, 220) : IM_COL32(80, 80, 80, 160), 3.0f);
                char label[2] = { static_cast<char>('1' + i), '\0' };
                const ImVec2 tsz = ImGui::CalcTextSize(label);
                dl->AddText({ p.x + (kSlotSz - tsz.x) * 0.5f,
                               p.y + (kSlotSz - tsz.y) * 0.5f }, txt, label);
            }
        }

        // オーバーレイ UI (表示モードボタン等、ブックマークスロット) をクリックした瞬間に
        // 背後の 3D ピッキングが同時に走ると選択が意図せず変わるため、このフレームのホバー
        // 状態を記録し、次フレームの PickEntity / 矩形選択開始を抑制する。
        m_prevOverlayHovered = bookmarkRowHovered || ImGui::IsAnyItemHovered();

        // F フォーカス / Delete / Ctrl+D / Esc / Ctrl+A は
        // EditorApp::RegisterDefaultHotkeys が HotkeyScope::SceneViewport として
        // 登録している。ここで直接キーを見ると、リバインドしても効かない
        // ショートカットが増え、F1 の一覧とも食い違うため書かない。

        // Map Editing Mode 中は数字キー 1-6 をツール切替に使う (下のブックマークより優先)。
        // ブックマークとツール切替が同じ 1-9 キーを共有するため、Map モードではツールの
        // 持ち替えを優先し往復操作を無くす。
        const bool mapToolConsumed = ctx.viewportFocused && HandleMapToolHotkeys(ctx);

        // Camera bookmarks: Shift+1~9 to save, 1~9 to recall.
        // Map モードでツール切替に消費されたフレームはブックマーク処理を丸ごとスキップする。
        if (ctx.viewportFocused && ctx.editorCamera && !mapToolConsumed) {
            static const ImGuiKey kNumKeys[9] = {
                ImGuiKey_1, ImGuiKey_2, ImGuiKey_3,
                ImGuiKey_4, ImGuiKey_5, ImGuiKey_6,
                ImGuiKey_7, ImGuiKey_8, ImGuiKey_9
            };
            const bool shiftHeld = ImGui::IsKeyDown(ImGuiKey_LeftShift)
                                || ImGui::IsKeyDown(ImGuiKey_RightShift);
            // Alt + 数字は軸ビュー (view.axis_*) が取る。ここで拾うと、視点を切り替える
        // つもりの Alt+1 がブックマーク 1 へ飛んでしまう。
            const bool altHeld = ImGui::IsKeyDown(ImGuiKey_LeftAlt)
                              || ImGui::IsKeyDown(ImGuiKey_RightAlt);
            for (int i = 0; i < 9 && !altHeld; ++i) {
                if (!ImGui::IsKeyPressed(kNumKeys[i])) {
                    continue;
                }
                // Map モード中は 1-6 をツールへ譲り、7-9 のみブックマークとして残す。
                if (ctx.mapEditingMode && i < 6) {
                    continue;
                }
                auto& bm = ctx.cameraBookmarks[i];
                if (shiftHeld) {
                    bm.position = ctx.editorCamera->m_position;
                    bm.rotation = ctx.editorCamera->m_rotation;
                    bm.valid    = true;
                } else if (bm.valid) {
                    ctx.requests.Post(request::TeleportCamera{});
                    ctx.teleportPosition      = bm.position;
                    ctx.teleportRotation      = bm.rotation;
                }
            }
        }
    }
    bool uiGizmoActive = false;
    if (isUIView && !inPlayOrPause) {
        DrawUISelectionOutlines(ctx, viewportMin, size);
        uiGizmoActive = DrawUIGizmo(ctx, viewportMin, size, m_uiGizmoDrag, m_uiGizmoDragStart, m_uiGizmoStartX, m_uiGizmoStartY, m_uiGizmoStartWidth, m_uiGizmoStartHeight, m_uiGizmoStartAngle, m_uiGizmoStartZ);
    }
    if (isUIView && !inPlayOrPause && viewportHovered
        && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !uiGizmoActive) {
        PickUIEntity(ctx, viewportMin, size);
    }

    // 矢印キーで選択 UI 要素を微移動する（ビューポートにキーボードフォーカスがあるときのみ）。
    if (isUIView && !inPlayOrPause) {
        HandleUINudge(ctx, ImGui::IsWindowFocused());
    }

    // TerrainTool: Sculpt / Paint 操作
    if (isSceneView && ctx.terrainTool && ctx.activeScene
        && !(ctx.playMode && !ctx.playMode->IsInEditor()))
    {
        const bool vpHovered = ImGui::IsWindowHovered();
        ctx.terrainTool->Update(
            ctx,
            *ctx.editorCamera,
            ImGui::GetIO().DeltaTime,
            vpHovered,
            viewportMin,
            size);
        if (ctx.showTerrainTool && !ctx.mapEditingMode) {
            ctx.terrainTool->OnEditorGUI(ctx);
        }
    }

    // Play / Pause の状態をビューポートの枠線で示す。
    if (isGameView && ctx.playMode && ctx.playMode->IsPlaying()) {
        ImGui::GetWindowDrawList()->AddRect(viewportMin, viewportMax, IM_COL32(80, 200, 80, 220), 0.0f, 0, 3.0f);
    } else if (isGameView && ctx.playMode && ctx.playMode->IsPaused()) {
        ImGui::GetWindowDrawList()->AddRect(viewportMin, viewportMax, IM_COL32(255, 180, 50, 220), 0.0f, 0, 3.0f);
    }

    if ((isSceneView || isGameView) && ctx.showStats && rawTexID && resources
        && m_statsFrame == resources->Lifetime().FrameStamp()) {
        DrawStatsOverlay(ctx, isSceneView ? "##scene_vp_stats" : "##game_vp_stats",
                         m_renderStats, m_gpuStats, *m_statsFrame);
    }

    m_controlPointLayers.Merge(viewportDrawList);
}

} // namespace fbzz::editor
