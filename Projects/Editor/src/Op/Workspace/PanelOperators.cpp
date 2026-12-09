/// @file    PanelOperators.cpp
/// @brief   ワークスペース (パネル表示 / UI スケール / Prefab 編集モード) の Operator。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// @note 表示トグルは m_panels 単一の出所から View メニューと AI が導出するが、AI にはパネルを列挙・開閉する手段が無かった。
/// @note viewport_capture が撮るのは Scene/Game の RT のみで、Console 等の中身や「今何が開いているか」は分からない。
/// @note m_panels を複製せず、そのまま引数で引ける操作として公開する (パネルが増えても操作は増えない)。
/// @see Docs/design/editor-operator-model.md §7
#include <Editor/EditorApp.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Panels/BuildOutput/BuildOutputPanel.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Panels/Preview/PreviewPanel.hpp>
#include <Editor/Asset/Browser/AssetSearch.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Scene/Editing/SceneQueryIndex.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Script/Authoring/SourceOpen.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/StringUtils.hpp>

#include <imgui.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

/// @brief UI スケールの許容範囲。唯一の定義場所で、View メニューのスライダーは operator の params 宣言 (hasRange / minValue / maxValue) から読み取る。
/// @note スライダー側に別定義すると人と AI で範囲がずれ、AI 側だけ BAD_ARG になりうる。
constexpr float kUiScaleMin = 0.7f;
constexpr float kUiScaleMax = 2.0f;

} // namespace

void PreviewPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    m_materialPreview.RegisterOperators(registry, "material.preview");
}

void InspectorPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    m_materialPreview.RegisterOperators(registry, "inspector.material.preview");
}

const BuildRecord* BuildOutputPanel::SelectedRecord(const BuildConsole& console) const
{
    const auto& history = console.History();
    for (const auto& record : history)
        if (record.id == m_selectedBuild) {
            return &record;
        }
    return console.Latest();
}

void BuildOutputPanel::ClearHistory(BuildConsole& console)
{
    console.ClearHistory();
    m_selectedBuild = 0;
}

void BuildOutputPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    EditorOperator inspect;
    inspect.id = "build.output.inspect";
    inspect.label = "Inspect Build Output";
    inspect.category = "Build";
    inspect.kind = OpKind::Query;
    inspect.desc = "Returns the build history, the selected diagnostics and raw log, and the raw log of the latest build.";
    inspect.poll = [](const OpContext& context, const OpArgs&) { return context.ctx.buildConsole != nullptr; };
    inspect.exec = [this](OpContext& context, const OpArgs&) {
        const auto& console = *context.ctx.buildConsole;
        const auto filters = [](const LogListView& view) {
            auto data = OpData::MakeObject();
            data.Set("search", std::string(view.FilterText()));
            data.Set("showInfo", view.ShowsSeverity(LogListSeverity::Info));
            data.Set("showWarnings", view.ShowsSeverity(LogListSeverity::Warning));
            data.Set("showErrors", view.ShowsSeverity(LogListSeverity::Error));
            data.Set("autoScroll", view.autoScroll);
            return data;
        };
        auto history = OpData::MakeArray();
        for (const auto& record : console.History()) {
            auto row = OpData::MakeObject();
            row.Set("startClock", record.startClock);
            row.Set("durationSec", record.durationSec);
            row.Set("exitCode", record.exitCode);
            row.Set("errors", record.errorCount);
            row.Set("warnings", record.warnCount);
            constexpr const char* states[] = {"building", "success", "failed", "cancelled"};
            row.Set("result", states[static_cast<int>(record.result)]);
            history.Push(std::move(row));
        }
        auto diagnostics = OpData::MakeArray();
        if (const auto* record = SelectedRecord(console)) {
            for (const auto& entry : record->diagnostics) {
                auto row = OpData::MakeObject();
                row.Set("severity", entry.severity == BuildDiagnostic::Severity::Error ? "error" : "warning");
                row.Set("file", entry.file);
                row.Set("line", entry.line);
                row.Set("column", entry.column);
                row.Set("code", entry.code);
                row.Set("message", entry.message);
                diagnostics.Push(std::move(row));
            }
        }
        auto result = OpData::MakeObject();
        result.Set("history", std::move(history));
        result.Set("diagnostics", std::move(diagnostics));
        int index = 0;
        int selectedIndex = -1;
        for (const auto& record : console.History()) {
            if (record.id == m_selectedBuild) {
                selectedIndex = index;
            }
            ++index;
        }
        result.Set("index", selectedIndex);
        result.Set("splitRatio", m_splitRatio);
        result.Set("currentFile", console.CurrentFile());
        result.Set("building", console.IsBuilding());
        result.Set("notificationVisible", console.HasActiveFailure());
        result.Set("diagnosticFilters", filters(m_diagView));
        result.Set("outputFilters", filters(m_rawView));
        result.Set("liveLog", console.LiveLog());
        const auto* selected = SelectedRecord(console);
        result.Set("selectedLog", !selected ? std::string{} : selected->result == BuildRecord::Result::Building
            ? console.LiveLog() : selected->rawLog);
        return OpResult::Data(std::move(result));
    };
    registry.Register(std::move(inspect));

    EditorOperator control;
    control.id = "build.output.control";
    control.label = "Control Build Output";
    control.category = "Build";
    control.kind = OpKind::Action;
    control.desc = "Operates on the history and display. filter filters the list, and open_source specifies the diagnostic index.";
    OpParam action;
    action.name = "action";
    action.enumValues = {"select", "latest", "clear", "focus_first_error", "dismiss_notification", "resize", "filter", "open_source"};
    control.params.push_back(std::move(action));
    OpParam index;
    index.name = "index";
    index.type = OpParamType::Int;
    index.required = false;
    control.params.push_back(std::move(index));
    OpParam ratio;
    ratio.name = "splitRatio";
    ratio.type = OpParamType::Float;
    ratio.required = false;
    ratio.hasRange = true;
    ratio.minValue = 0.1f;
    ratio.maxValue = 0.85f;
    control.params.push_back(std::move(ratio));
    control.params.push_back({"list", OpParamType::String, "Log list", false, {}});
    control.params.back().enumValues = {"diagnostics", "output"};
    control.params.push_back({"search", OpParamType::String, "Search text", false, {}});
    for (const char* key : {"showInfo", "showWarnings", "showErrors", "autoScroll"}) {
        control.params.push_back({key, OpParamType::Bool, "Log list display flag", false, {}});
    }
    control.poll = [](const OpContext& context, const OpArgs&) { return context.ctx.buildConsole != nullptr; };
    control.exec = [this](OpContext& context, const OpArgs& args) {
        auto& console = *context.ctx.buildConsole;
        const auto actionName = args.GetString("action");
        if (actionName == "select") {
            const auto selected = args.GetInt("index", -1);
            if (selected < 0 || selected >= static_cast<int>(console.History().size())) {
                return OpResult::Err("BAD_ARG", "index");
            }
            m_selectedBuild = console.History()[static_cast<std::size_t>(selected)].id;
        } else if (actionName == "latest") {
            m_selectedBuild = 0;
        } else if (actionName == "clear") {
            ClearHistory(console);
        } else if (actionName == "focus_first_error") {
            RequestFocusFirstError();
        } else if (actionName == "dismiss_notification") {
            console.DismissNotification();
        } else if (actionName == "open_source") {
            const auto* record = SelectedRecord(console);
            const int index = args.GetInt("index", -1);
            if (!record || index < 0 || static_cast<size_t>(index) >= record->diagnostics.size()
                || record->diagnostics[static_cast<size_t>(index)].file.empty()) {
                return OpResult::Err("NO_DIAGNOSTIC_SOURCE", "index");
            }
            const auto& diagnostic = record->diagnostics[static_cast<size_t>(index)];
            OpenSourceInExternalEditor(diagnostic.file, diagnostic.line);
        } else if (actionName == "filter") {
            const auto list = args.GetString("list");
            if (list != "diagnostics" && list != "output") {
                return OpResult::Err("BAD_ARG", "list");
            }
            auto& view = list == "diagnostics" ? m_diagView : m_rawView;
            if (args.Has("search") && !view.SetFilterText(args.GetString("search"))) {
                return OpResult::Err("BAD_ARG", "search");
            }
            if (args.Has("showInfo")) {
                view.SetShowSeverity(LogListSeverity::Info, args.GetBool("showInfo"));
            }
            if (args.Has("showWarnings")) {
                view.SetShowSeverity(LogListSeverity::Warning, args.GetBool("showWarnings"));
            }
            if (args.Has("showErrors")) {
                view.SetShowSeverity(LogListSeverity::Error, args.GetBool("showErrors"));
            }
            if (args.Has("autoScroll")) {
                view.autoScroll = args.GetBool("autoScroll");
            }
        } else if (actionName == "resize") {
            const auto splitRatio = args.GetFloat("splitRatio", 0.0f);
            if (!(splitRatio >= 0.1f && splitRatio <= 0.85f)) {
                return OpResult::Err("BAD_ARG", "splitRatio");
            }
            m_splitRatio = splitRatio;
        } else {
            return OpResult::Err("BAD_ARG", "action");
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(control));
}

namespace {

void RegisterSearchOperators(OperatorRegistry& registry)
{
    EditorOperator search;
    search.id = "search.everything";
    search.label = "Search Everything";
    search.category = "Workspace";
    search.kind = OpKind::Query;
    search.desc = "Searches scenes and assets using the same name index as Search Everything.";
    OpParam query;
    query.name = "query";
    search.params.push_back(std::move(query));
    search.poll = [](const OpContext& context, const OpArgs&) { return !context.ctx.projectRoot.empty(); };
    search.exec = [](OpContext& context, const OpArgs& args) {
        const auto queryText = args.GetString("query");
        if (queryText.empty() || queryText.size() >= 256) {
            return OpResult::Err("BAD_ARG", "query");
        }
        auto objects = OpData::MakeArray();
        auto assets = OpData::MakeArray();
        auto& ctx = context.ctx;
        AssetSearch::SetProjectRoot(ctx.projectRoot);
        if (ctx.activeScene) {
            auto& world = *ctx.activeScene;
            SceneQueryIndex index;
            index.Refresh(world, 0);
            for (const auto id : index.FindNames(queryText, 100)) {
                const auto* object = world.GetGameObject(id);
                if (!object) {
                    continue;
                }
                auto row = OpData::MakeObject();
                row.Set("id", object->instanceId);
                row.Set("name", object->name);
                objects.Push(std::move(row));
            }
        }
        for (const auto& hit : AssetSearch::Query(queryText)) {
            auto row = OpData::MakeObject();
            row.Set("path", hit.entry->relativePath);
            row.Set("name", hit.entry->filename);
            row.Set("score", hit.score);
            assets.Push(std::move(row));
        }
        auto data = OpData::MakeObject();
        data.Set("objects", std::move(objects));
        data.Set("assets", std::move(assets));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(search));

    EditorOperator focus;
    focus.id = "search.focus_object";
    focus.label = "Focus Search Object";
    focus.category = "Workspace";
    focus.kind = OpKind::Action;
    focus.desc = "Selects the object from the search results and moves the Scene camera to it.";
    OpParam node;
    node.name = "node";
    focus.params.push_back(std::move(node));
    focus.exec = [](OpContext& context, const OpArgs& args) {
        auto& ctx = context.ctx;
        auto* object = ctx.activeScene ? ctx.activeScene->FindByGuid(args.GetString("node")) : nullptr;
        if (!object) {
            return OpResult::Err("NODE_NOT_FOUND", "node");
        }
        SelectEntity(ctx, object->GetID());
        ctx.focusTargetPosition = object->transform.worldPosition;
        ctx.focusTargetRadius = 0.0f;
        ctx.requests.Post(request::FocusOnSelected{});
        return OpResult::Ok();
    };
    registry.Register(std::move(focus));

    EditorOperator refresh;
    refresh.id = "search.refresh";
    refresh.label = "Refresh Search Index";
    refresh.category = "Workspace";
    refresh.kind = OpKind::Action;
    refresh.desc = "Rebuilds the asset index shared with Search Everything.";
    refresh.poll = [](const OpContext& context, const OpArgs&) { return !context.ctx.projectRoot.empty(); };
    refresh.exec = [](OpContext& context, const OpArgs&) {
        if (AssetSearch::ProjectRoot() == context.ctx.projectRoot) {
            AssetSearch::Rebuild();
        } else {
            AssetSearch::SetProjectRoot(context.ctx.projectRoot);
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(refresh));
}

} // namespace

/// @brief パネルを名前で引く。ウィンドウ名 → View メニュー名の順に、大小無視の完全一致。
/// @note 部分一致にすると意図しないパネルに当たりうる。候補は panel.list で全部返すので曖昧一致は不要。
IPanel* EditorApp::FindPanelByName(const std::string& name) const
{
    for (const auto& panel : m_panels)
        if (util::StringUtils::EqualsCI(panel->GetWindowName(), name)) {
            return panel.get();
        }
    for (const auto& panel : m_panels)
        if (util::StringUtils::EqualsCI(panel->GetViewMenuName(), name)) {
            return panel.get();
        }
    return nullptr;
}

void EditorApp::CaptureNormalPanelVisibility()
{
    // Map Mode / Play Maximized 中は panel->visible がその一時レイアウト用に潰されている。
    // 入る前に控えたスナップショットがあるなら、そちらが「通常の開閉状態」。
    const std::vector<bool>* snapshot = nullptr;
    if (m_playMode.IsViewportLayoutActive() && m_playMode.PanelVisibilityBeforeLayout().size() == m_panels.size()) {
        snapshot = &m_playMode.PanelVisibilityBeforeLayout();
    } else if (m_ctx.mapEditingMode && m_normalPanelVisibility.size() == m_panels.size()) {
        snapshot = &m_normalPanelVisibility;
    }

    m_settings.panelState.visibility.clear();
    for (std::size_t index = 0; index < m_panels.size(); ++index) {
        const IPanel& panel = *m_panels[index];
        // View > Panels に出ないパネル (Build Settings / IBL Bake / Map Editor) は
        // 開閉が操作や編集モードに従属する。復元すると自分で開いた覚えの無い窓が出る。
        if (!panel.ShowInViewMenu()) {
            continue;
        }
        const bool open = snapshot ? (*snapshot)[index] : panel.visible;
        m_settings.panelState.visibility.emplace_back(panel.GetWindowName(), open);
    }
}

void EditorApp::RestorePanelVisibility()
{
    if (m_settings.panelState.visibility.empty()) {
        return;
    }

    for (auto& panel : m_panels) {
        if (!panel->ShowInViewMenu()) {
            continue;
        }
        const std::string name = panel->GetWindowName();
        const auto it = std::find_if(
            m_settings.panelState.visibility.begin(), m_settings.panelState.visibility.end(),
            [&name](const auto& entry) { return entry.first == name; });
        // 保存に無いパネル (このバージョンで増えたもの) は既定の表示のままにする。
        if (it != m_settings.panelState.visibility.end()) {
            panel->visible = it->second;
        }
    }
}

void EditorApp::InvokePanelFocus(IPanel* panel)
{
    if (panel == nullptr) {
        return;
    }
    OpArgs args;
    args.Set("panel", std::string(panel->GetWindowName()));
    InvokeOperator("panel.focus", args);
}

void EditorApp::RegisterPanelOperators()
{
    RegisterSearchOperators(m_operators);
    // パネルの目録 (Query)
    // 名前を知らなければ panel.set_visible は呼べない。ウィンドウ名と表示ラベルは別物なので、AI が画面の文言から推測すると外す。
    {
        EditorOperator op;
        op.id       = "panel.list";
        op.label    = "List Panels";
        op.category = "Panels";
        op.desc     = "Returns the list of editor panels and their visibility. name can be passed as is to the panel argument of panel.set_visible / "
                      "panel.focus.";
        op.kind     = OpKind::Query;
        op.exec = [this](OpContext&, const OpArgs&) -> OpResult {
            OpData panels = OpData::MakeArray();
            for (const auto& panel : m_panels) {
                OpData entry = OpData::MakeObject();
                entry.Set("name", OpData(std::string(panel->GetWindowName())));
                entry.Set("label", OpData(std::string(panel->GetViewMenuName())));
                entry.Set("visible", OpData(panel->visible));
                // visible と「実際に描かれたか」は別物。ドッキングされたタブが
                // 非アクティブなら visible は true のまま中身は 1 px も出ない。
                // 見えている前提で撮ると、無い画を探すことになる。
                entry.Set("contentRendered", OpData(panel->WasContentRendered()));
                entry.Set("inViewMenu", OpData(panel->ShowInViewMenu()));
                panels.Push(std::move(entry));
            }
            OpData data = OpData::MakeObject();
            data.Set("count", OpData(static_cast<int>(m_panels.size())));
            data.Set("panels", std::move(panels));
            return OpResult::Data(std::move(data));
        };
        m_operators.Register(std::move(op));
    }

    // 表示の切り替え
    {
        EditorOperator op;
        op.id       = "panel.set_visible";
        op.label    = "Show / Hide Panel";
        op.category = "Panels";
        op.desc     = "Shows or hides a panel. Toggles when visible is omitted.";
        op.kind     = OpKind::Action;

        OpParam panelParam;
        panelParam.name = "panel";
        panelParam.type = OpParamType::String;
        panelParam.desc = "name returned by panel.list (or the View menu name)";
        OpParam visibleParam;
        visibleParam.name     = "visible";
        visibleParam.type     = OpParamType::Bool;
        visibleParam.desc     = "Toggles the current value when omitted";
        visibleParam.required = false;
        op.params = { panelParam, visibleParam };

        op.poll = [this](const OpContext&, const OpArgs& args) {
            // 引数なしの評価 (メニュー / パレット) では「操作自体は使える」と答える。
            // 対象が決まらないうちに false を返すと、パレットで常に淡色表示になる。
            if (!args.Has("panel")) {
                return true;
            }
            return FindPanelByName(args.GetString("panel")) != nullptr;
        };
        op.checked = [this](const OpContext&, const OpArgs& args) {
            const IPanel* panel = FindPanelByName(args.GetString("panel"));
            return panel != nullptr && panel->visible;
        };
        op.exec = [this](OpContext&, const OpArgs& args) -> OpResult {
            const std::string name  = args.GetString("panel");
            IPanel*           panel = FindPanelByName(name);
            if (panel == nullptr)
                return OpResult::Err("UNKNOWN_PANEL",
                                     "No such panel: " + name + " (list panels with panel.list)");

            const bool next = args.Has("visible") ? args.GetBool("visible") : !panel->visible;
            OpResult result;
            result.noChange = (next == panel->visible);
            panel->visible  = next;
            result.message  = next ? "Shown" : "Hidden";
            return result;
        };
        m_operators.Register(std::move(op));
    }

    // フォーカス
    // set_visible と分ける理由: 表示済みでも背面タブは描かれない (IPanel::WasContentRendered)。直し方が再表示でなく前面化なので別操作にする。
    {
        EditorOperator op;
        op.id       = "panel.focus";
        op.label    = "Focus Panel";
        op.category = "Panels";
        op.desc     = "Shows a panel and brings the docked tab to the front."
                      "Even with visible=true, the contents are not drawn if the tab is in the background,"
                      "so use this when you want to show the contents.";
        op.kind     = OpKind::Action;

        OpParam panelParam;
        panelParam.name = "panel";
        panelParam.type = OpParamType::String;
        panelParam.desc = "name returned by panel.list";
        op.params = { panelParam };

        op.poll = [this](const OpContext&, const OpArgs& args) {
            if (!args.Has("panel")) {
                return true;
            }
            return FindPanelByName(args.GetString("panel")) != nullptr;
        };
        op.exec = [this](OpContext&, const OpArgs& args) -> OpResult {
            const std::string name  = args.GetString("panel");
            IPanel*           panel = FindPanelByName(name);
            if (panel == nullptr)
                return OpResult::Err("UNKNOWN_PANEL",
                                     "No such panel: " + name + " (list panels with panel.list)");
            panel->visible = true;
            // AI バスの drain は ImGui::NewFrame の後 (EditorApp::OnUpdate) なので、
            // ここから ImGui を呼んでよい。次のフレームまで持ち越す必要がない。
            ImGui::SetWindowFocus(panel->GetWindowName());
            return OpResult::Ok();
        };
        m_operators.Register(std::move(op));
    }

    // UI スケール
    // View メニューのスライダーにしか無いと、エディター全体のスクリーンショットで文字が潰れたとき AI に撮り直す手段が無い。
    {
        EditorOperator op;
        op.id       = "view.set_ui_scale";
        op.label    = "Set UI Scale";
        op.category = "Viewport";
        op.desc     = "Sets the scale of the whole editor UI (fonts and spacing). Persisted in the settings.";
        op.kind     = OpKind::Action;

        OpParam scaleParam;
        scaleParam.name     = "scale";
        scaleParam.type     = OpParamType::Float;
        scaleParam.desc     = "Scale";
        scaleParam.hasRange = true;
        scaleParam.minValue = kUiScaleMin;
        scaleParam.maxValue = kUiScaleMax;
        op.params = { scaleParam };

        op.exec = [this](OpContext& c, const OpArgs& args) -> OpResult {
            const float scale = args.GetFloat("scale", 1.0f);
            OpResult result;
            result.noChange   = (scale == c.ctx.editorUiScale);
            c.ctx.editorUiScale = scale;
            EditorTheme::SetUiScale(scale);
            return result;
        };
        m_operators.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "view.reset_ui_scale";
        op.label    = "Reset UI Scale";
        op.category = "Viewport";
        op.desc     = "Resets the UI scale to 1.0x.";
        op.kind     = OpKind::Action;
        op.poll = [](const OpContext& c, const OpArgs&) { return c.ctx.editorUiScale != 1.0f; };
        op.exec = [](OpContext& c, const OpArgs&) -> OpResult {
            c.ctx.editorUiScale = 1.0f;
            EditorTheme::SetUiScale(1.0f);
            return OpResult::Ok();
        };
        m_operators.Register(std::move(op));
    }

    // Prefab 編集モードの離脱
    // File メニューの Close Prefab に operator が無く、Prefab 編集中は scene.open/new が poll で拒否されるため、AI に出る手段が無かった。
    // 要求は ProcessPrefabEditRequests がフレーム先頭で処理する。パネル描画中にシーンを差し替えると破棄済み GameObject を掴むため、ここでは要求のみ立てる。
    {
        EditorOperator op;
        op.id       = "prefab.close";
        op.label    = "Close Prefab";
        op.category = "File";
        op.desc     = "Exits Prefab edit mode and returns to the original scene.";
        op.caution  = "Unsaved Prefab changes are lost (save first with scene.save).";
        op.kind     = OpKind::Action;
        op.poll = [](const OpContext& c, const OpArgs&) { return c.ctx.InPrefabEditMode(); };
        op.exec = [](OpContext& c, const OpArgs&) -> OpResult {
            c.ctx.requests.Post(request::ClosePrefabEdit{});
            return OpResult::Ok();
        };
        m_operators.Register(std::move(op));
    }
}

} // namespace fbzz::editor
