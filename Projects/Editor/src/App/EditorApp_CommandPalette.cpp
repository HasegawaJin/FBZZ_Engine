/// @file    EditorApp_CommandPalette.cpp
/// @brief   コマンドパレット (Ctrl+K): アクションを名前で検索して即実行するクイックランチャー。
/// @author  Hasegawa Jin
/// @date    2026-07-20
///
/// @note パネル・メニュー階層が多く、目的の操作へ到達する導線が深い。
/// @note キーボードだけで検索→実行できる横断的な入口を用意して、発見性を上げる。
#include <Editor/EditorApp.hpp>
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/Op/EditorMenuCatalog.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace fbzz::editor {

void EditorApp::RefreshPaletteAssetIndex()
{
    m_paletteAssetPaths.clear();
    if (m_ctx.projectRoot.empty()) {
        return;
    }

    const std::filesystem::path assetsDir =
        asset::ProjectAssetsDirPath(util::path_util::FromUtf8(m_ctx.projectRoot));
    if (!util::file_io::Exists(assetsDir)) {
        return;
    }

    // ユーザーが「開きたい」主要アセットのみ索引する。中間/生成物 (.meta 等) はノイズなので除外。
    static const std::unordered_set<std::string> kIncludeExt = {
        ".scene", ".prefab", ".mat", ".fbx", ".obj", ".gltf", ".glb",
        ".png", ".jpg", ".jpeg", ".tga", ".dds", ".hdr",
        ".hlsl", ".hlsli", ".hpp", ".cpp", ".h", ".cs", ".lua",
        ".anim", ".animcontroller", ".vfx", ".skel", ".sequence", ".behaviortree",
        ".wav", ".mp3", ".ogg", ".flac", ".synth",
        ".terrain", ".asset", ".fzdata", ".physmat",
    };
    for (const auto& p : util::dir_util::ListFilesRecursive(assetsDir)) {
        const std::string ext = util::StringUtils::ToLower(
            util::path_util::ToUtf8(p.extension()));
        if (!kIncludeExt.contains(ext)) {
            continue;
        }
        m_paletteAssetPaths.push_back(util::path_util::ToUtf8(p));
        // 暴走防止の上限
        if (m_paletteAssetPaths.size() >= 5000) {
            break;
        }
    }
}

void EditorApp::DrawCommandPalette(EditorContext& ctx)
{
    constexpr const char* kPopupId = "##command_palette";

    // ホットキー / メニューからの起動要求を受けてポップアップを開く。
    if (m_commandPaletteOpen) {
        m_commandPaletteOpen = false;
        m_commandPaletteQuery[0] = '\0';
        m_commandPaletteSel = -1;
        m_commandPaletteFocus = true;
        // 開いた瞬間のアセット一覧をスナップショット
        RefreshPaletteAssetIndex();
        ImGui::OpenPopup(kPopupId);
    }

    // 画面上部中央に配置する。
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(
        { vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.22f },
        ImGuiCond_Appearing, { 0.5f, 0.0f });
    const float paletteWidth = std::min(vp->WorkSize.x * 0.94f, ImGui::GetFontSize() * 40.0f);
    ImGui::SetNextWindowSize({ paletteWidth, 0.0f }, ImGuiCond_Always);

    if (!ImGui::BeginPopup(kPopupId, ImGuiWindowFlags_NoMove)) {
        return;
    }

    // コマンド一覧を毎フレーム構築する
    // パネル表示状態や検索クエリ由来の動的要素が混ざるため開いている間に作り直す。
    // 「操作」自体の正本は OperatorRegistry で、ここでは列挙するだけ。
    /// @see Docs/design/editor-operator-model.md
    struct Command {
        std::string           category; ///< 分類名。
        std::string           label; ///< 表示名。
        std::function<void()> action; ///< 実行する処理。
        bool                  enabled = true; ///< 実行できるか。
        std::string           context; ///< 表示名の後ろに添える補足と、検索の対象にする文脈。
    };
    std::vector<Command> cmds;
    const auto add = [&](const char* cat, std::string label,
                         std::function<void()> fn, bool enabled = true, std::string context = {}) {
        if (!context.empty() && (context.back() == '/' || context.back() == '\\')) {
            context.pop_back();
        }
        cmds.push_back({ cat, std::move(label), std::move(fn), enabled, std::move(context) });
    };

    // クエリが空のときは Recent Scenes を先頭に提示し、素早い再オープンを可能にする。
    if (m_commandPaletteQuery[0] == '\0') {
        for (const std::string& sp : m_settings.sceneFile.recent) {
            const bool exists = util::file_io::Exists(sp);
            add("Recent", util::path_util::GetFilename(sp), [this, sp] { m_sceneDocument->RequestOpenScenePath(sp); }, exists, util::path_util::GetDirectory(sp));
        }
    }

    // 登録済みの操作
    // 表示名・分類・実行可否・実体はすべてレジストリ側にある。
    // ここに操作を書き足すことはない (足すなら BuiltinOperators.cpp へ)。
    {
        const OpContext opContext = MakeOpContext();
        // パレットは引数を渡せないので、poll も引数なしで評価する。
        // 対象を引数で指定する操作は「選択中のもの」を暗黙の対象として判定される。
        const OpArgs noArgs;
        for (const EditorOperator& op : m_operators.All()) {
            // Query は状態を読むだけで、パレットから実行する意味がない (AI 用)。
            if (op.kind == OpKind::Query) {
                continue;
            }
            if (op.id == "panel.focus" || op.id == "panel.set_visible") {
                continue;
            }

            // 必須引数を持つ操作は、値を決めずに並べても押した瞬間 BAD_ARG になる。
            // ただし必須引数が 1 つで値が enumValues に宣言されている排他選択は、
            // 値ごとに 1 行へ展開すれば普通の操作として扱えるため例外にする。
            const std::vector<OpParam>& params = op.params;
            const bool singleEnumParam =
                params.size() >= 1 && params[0].required && !params[0].enumValues.empty() && std::none_of(params.begin() + 1, params.end(), [](const OpParam& p) { return p.required; });

            if (singleEnumParam) {
                const std::string id        = op.id;
                const std::string paramName = params[0].name;
                for (const std::string& value : params[0].enumValues) {
                    OpArgs args;
                    args.Set(paramName, value);
                    const bool enabled = !op.poll || op.poll(opContext, args);
                    add(op.category.c_str(), op.label + ": " + value,
                        [this, id, paramName, value] {
                            OpArgs invokeArgs;
                            invokeArgs.Set(paramName, value);
                            RunOperator(id, invokeArgs);
                        },
                        enabled);
                }
                continue;
            }

            const bool hasRequiredParam = std::any_of(
                params.begin(), params.end(), [](const OpParam& p) { return p.required; });
            if (hasRequiredParam) {
                continue;
            }

            const std::string id = op.id;
            add(op.category.c_str(), op.label,
                [this, id] { RunOperator(id); },
                !op.poll || op.poll(opContext, noArgs));
        }
    }

    // パネル操作は登録済み ID の投影。前面化と非表示を分け、表示済みの背面タブへも一度で到達する。
    for (const auto& group : BuildPanelMenu(m_panels)) {
        for (const auto& entry : group.entries) {
            const IPanel* panel = entry.panel;
            const std::string panelName = panel->GetWindowName();
            const std::string category = group.category.empty() ? "View" : group.category;
            add(category.c_str(), std::string(panel->visible ? "Focus: " : "Show: ") + panel->GetViewMenuName(),
                [this, panelName] {
                    OpArgs args;
                    args.Set("panel", panelName);
                    RunOperator("panel.focus", args);
                });
            if (panel->visible) {
                add(category.c_str(), std::string("Hide: ") + panel->GetViewMenuName(), [this, panelName] {
                    OpArgs args;
                    args.Set("panel", panelName);
                    args.Set("visible", false);
                    RunOperator("panel.set_visible", args);
                });
            }
        }
    }

    // 検索欄
    if (m_commandPaletteFocus) {
        ImGui::SetKeyboardFocusHere();
        m_commandPaletteFocus = false;
    }
    ImGui::SetNextItemWidth(-1.0f);
    const std::string previousQuery = m_commandPaletteQuery;
    const bool entered = ImGui::InputTextWithHint(
        "##cmd_query", LOCT("Search commands, objects and assets..."),
        m_commandPaletteQuery, sizeof(m_commandPaletteQuery),
        ImGuiInputTextFlags_EnterReturnsTrue);

    // フィルタ (部分一致・大小無視)。ラベルとカテゴリの両方を対象にする。
    const std::string query = m_commandPaletteQuery;

    // Go to Anything: クエリ入力時のみアセット / GameObject を動的に候補追加する
    // 空クエリで全アセット/全オブジェクトを並べると膨大になるため、絞り込み時だけ列挙する。
    if (!query.empty()) {
        const bool pathQuery = query.find_first_of("/\\") != std::string::npos;
        // アセット (ファイル名の部分一致)。開き方の振り分けは asset.open が持つ。
        // 同じ振り分けを複数箇所へ書き写すと拡張子ごとに抜けが出るため、
        // operator へ一本化して足すと全経路へ同時に効くようにする。
        int assetHits = 0;
        for (const std::string& path : m_paletteAssetPaths) {
            // 候補が溢れないよう上限を設ける
            if (assetHits >= 50) {
                break;
            }
            const std::string name = util::path_util::GetFilename(path);
            if (!util::StringUtils::ContainsCI(pathQuery ? path : name, query)) {
                continue;
            }
            ++assetHits;
            add("Asset", name, [this, path] {
                OpArgs args;
                args.Set("path", path);
                RunOperator("asset.open", args);
            }, true, util::path_util::GetDirectory(path));
        }
        // GameObject (名前の部分一致)。選択してビューをフォーカスする。
        if (ctx.activeScene) {
            int goHits = 0;
            for (auto& go : ctx.activeScene->GameObjects()) {
                if (goHits >= 50) {
                    break;
                }
                if (!pathQuery && !util::StringUtils::ContainsCI(go.name, query)) {
                    continue;
                }
                std::string parentPath;
                for (auto* parent = go.GetParent(); parent; parent = parent->GetParent()) {
                    parentPath = parent->name + (parentPath.empty() ? "" : "/" + parentPath);
                }
                const std::string objectPath = parentPath.empty() ? go.name : parentPath + "/" + go.name;
                if (pathQuery && !util::StringUtils::ContainsCI(objectPath, query)) {
                    continue;
                }
                ++goHits;
                const scene::EntityID id = go.GetID();
                const math::Vector3   wp = go.transform.worldPosition;
                add("Object", go.name, [id, wp, &ctx] {
                    SelectEntity(ctx, id);
                    ctx.focusTargetPosition    = wp;
                    // バウンズ不明時は既定距離フォーカス
                    ctx.focusTargetRadius      = 0.0f;
                    ctx.requests.Post(request::FocusOnSelected{});
                }, true, std::move(parentPath));
            }
        }
    }

    std::vector<int> filtered;
    filtered.reserve(cmds.size());
    for (int i = 0; i < static_cast<int>(cmds.size()); ++i) {
        // 原文と訳の両方に当てる。日本語表示中でも英語の操作名で引けること ──
        // 資料もログも英語で、覚えているのが "Frame Selected" のときに引けないと、
        // パレットは «知っている名前で呼ぶ» 道具でなくなる。
        if (query.empty()
            || util::StringUtils::ContainsCI(cmds[i].label, query)
            || util::StringUtils::ContainsCI(loc::RuntimeText(cmds[i].label.c_str()), query)
            || util::StringUtils::ContainsCI(cmds[i].category, query)
            || util::StringUtils::ContainsCI(cmds[i].context + "/" + cmds[i].label, query)
            || util::StringUtils::ContainsCI(LOCT(cmds[i].category.c_str()), query)) {
            filtered.push_back(i);
        }
    }

    // 選択インデックスをクランプし、上下キーで移動する。
    const int resultCount = static_cast<int>(filtered.size());
    const auto moveSelection = [&](int direction) {
        int row = m_commandPaletteSel;
        if (row < 0 && direction < 0) {
            row = 0;
        }
        for (int i = 0; i < resultCount; ++i) {
            row = (row + direction + resultCount) % resultCount;
            if (cmds[filtered[row]].enabled) {
                m_commandPaletteSel = row;
                return;
            }
        }
        m_commandPaletteSel = -1;
    };
    const bool up = ImGui::IsKeyPressed(ImGuiKey_UpArrow);
    const bool down = ImGui::IsKeyPressed(ImGuiKey_DownArrow);
    if (query != previousQuery || m_commandPaletteSel >= resultCount) {
        m_commandPaletteSel = -1;
        if (!query.empty()) {
            moveSelection(1);
        }
    } else if (down || up) {
        moveSelection(down ? 1 : -1);
    }

    // 実行ヘルパー。
    const auto runSelected = [&]() {
        if (m_commandPaletteSel < 0 || m_commandPaletteSel >= static_cast<int>(filtered.size())) {
            return;
        }
        const Command& c = cmds[filtered[m_commandPaletteSel]];
        if (!c.enabled || !c.action) {
            return;
        }
        c.action();
        ImGui::CloseCurrentPopup();
    };

    ImGui::Separator();

    // 結果リスト
    const float listH = std::min(vp->WorkSize.y * 0.55f, ImGui::GetTextLineHeightWithSpacing() * 12.0f);
    ImGui::BeginChild("##cmd_list", { 0.0f, listH }, false);
    for (int row = 0; row < static_cast<int>(filtered.size()); ++row) {
        const Command& c = cmds[filtered[row]];
        const bool selected = (row == m_commandPaletteSel);
        ImGui::PushID(row);
        if (!c.enabled) {
            ImGui::BeginDisabled();
        }

        // "カテゴリ  ラベル" を 1 行で表示。選択行は Selectable のハイライトで示す。
        // 桁を "%-8s" で揃えないのは、空白詰めがバイト数基準で効くため。1 文字 3 バイトの
        // 日本語では詰め幅がずれるので、文字数でなく px で列幅を決めて言語非依存にする。
        const float catWidth = ImGui::GetFontSize() * 5.5f;
        const float gap      = ImGui::GetFontSize() * 0.6f;
        const ImVec2 rowPos  = ImGui::GetCursorScreenPos();

        // 当たり判定は行全体。文字は上から重ねて描く。
        if (ImGui::Selectable("##row", selected)) {
            m_commandPaletteSel = row;
            if (c.enabled && c.action) {
                c.action();
            }
            ImGui::CloseCurrentPopup();
        }

        const float labelWidth = std::max(ImGui::GetContentRegionAvail().x - catWidth - gap,
                                          ImGui::GetFontSize() * 4.0f);
        const ImU32 catColor   = EditorTheme::ColorU32(
            ThemeColor::TextFaint, c.enabled ? 1.0f : 0.5f);
        const ImU32 labelColor = EditorTheme::ColorU32(
            c.enabled ? ThemeColor::Text : ThemeColor::TextFaint, c.enabled ? 1.0f : 0.6f);

        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddText(rowPos, catColor,
                          widgets::ElideToWidth(LOCT(c.category.c_str()), catWidth).c_str());
        const std::string label = c.context.empty() ? loc::RuntimeText(c.label.c_str())
            : std::string(loc::RuntimeText(c.label.c_str())) + "  ·  " + c.context;
        const auto displayLabel = widgets::ElideToWidth(label.c_str(), labelWidth);
        drawList->AddText({ rowPos.x + catWidth + gap, rowPos.y }, labelColor, displayLabel.c_str());
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && (!c.enabled || displayLabel != label)) {
            if (c.enabled) {
                ImGui::SetTooltip("%s", label.c_str());
            } else {
                ImGui::SetTooltip("%s\n%s", label.c_str(), LOCT("Unavailable with the current selection or mode."));
            }
        }
        if (!c.enabled) {
            ImGui::EndDisabled();
        }

        // 選択行が見えるようスクロール追従する。
        if (selected && (up || down || query != previousQuery)) {
            ImGui::SetScrollHereY(0.5f);
        }
        ImGui::PopID();
    }
    if (filtered.empty()) {
        ImGui::TextDisabled("  %s", LOCT("No matching commands"));
    }
    ImGui::EndChild();

    // Enter (入力欄でも) で選択実行、Esc で閉じる。
    if (entered) {
        runSelected();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        ImGui::CloseCurrentPopup();
    }

    ImGui::EndPopup();
}

} // namespace fbzz::editor
