/// @file    ProjectSettingsPanel.cpp
/// @brief   プロジェクト設定とエディターの個人設定を編集するパネル。
/// @author  Hasegawa Jin
/// @date    2026-05-23
#include <Editor/Panels/Project/ProjectSettingsPanel.hpp>
#include "../../UI/PanelToolbar.hpp"
#include <Editor/Util/LocalClock.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/Widgets/FileDialog.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Import/Fbx/FbxImportTool.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Project/ProjectSettingsEditing.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/References/GuidRefCodec.hpp>
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Application.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Input/Gamepad.hpp>
#include <Engine/Input/InputActionMap.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Graphics/Frame/Diagnostics/PipelineDiagnostics.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Editor/Import/Fbx/FbxImportPresetOptions.hpp>
#include <toml++/toml.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <sstream>
#include <string>
#include <type_traits>
#include <vector>

namespace fbzz::editor {

namespace {

using Section = ProjectSettingsPanel::Section;

/// @brief 差分印を置くための左の余白 [px]。
constexpr float kMarkerGutter = 6.0f;
/// @brief Input.inputactions を書き出すまでの待ち [s]。ProjectSettings の自動保存と揃える。
constexpr float kInputSaveDelay = 1.0f;

/// @note px 直値だと UI スケールを上げたときに名前がはみ出す (日本語だと «アプリケーション» が最初に溢れる)。
float SidebarWidth()
{
    return ImGui::GetFontSize() * 11.0f;
}

struct SectionInfo {
    const char* name;
    const char* description;
    /// @brief 名前には出てこないが、そのセクションで探されそうな語。
    const char* keywords;
};

constexpr SectionInfo kSections[] = {
    { "Application",   "Frame rate, startup scenes, screen size and cursor images.",
      "fps scene startup screen resolution window cursor 解像度 画面 シーン" },
    { "Player",        "Customize the startup screen for standalone games.",
      "standalone splash startup loading スタンドアロン 起動画面 読み込み" },
    { "Graphics",      "Rendering pipeline, shadows and debug overlays.",
      "render pipeline shadow cascade pcss debug outline navmesh 描画 影" },
    { "Physics",       "Simulation rate, gravity and which layers collide.",
      "gravity substep hz collision matrix 重力 衝突" },
    { "Input",         "Game input bindings, saved to Input.inputactions.",
      "gamepad key binding axis action pad キー 入力" },
    { "Audio",         "Master volume, voice limit and mixer buses.",
      "volume bus mixer reverb bgm se 音量" },
    { "Tags & Layers", "Names used to classify GameObjects.",
      "tag layer タグ レイヤー" },
    { "Import",        "Defaults and presets for new FBX imports.",
      "fbx preset model texture compression インポート" },
    { "Preferences",   "Your personal editor settings, saved to editor_settings.toml.",
      "editor language hot reload sound 言語 日本語 ホットリロード" },
};
static_assert(std::size(kSections) == static_cast<std::size_t>(Section::Count));

const SectionInfo& Info(Section section)
{
    return kSections[static_cast<std::size_t>(section)];
}

bool ContainsCI(const char* text, const char* query)
{
    return text != nullptr && util::StringUtils::ContainsCI(text, query);
}

/// @brief 原文と訳の両方に当てる。日本語表示のまま英語の資料の語で引けるようにする。
bool LabelHits(const char* label, const char* query)
{
    return ContainsCI(label, query) || ContainsCI(LOCT(label), query);
}

const ProjectSettings& ProjectDefaults()
{
    static const ProjectSettings defaults = ProjectSettings::Default();
    return defaults;
}

const EditorSettings& EditorDefaults()
{
    static const EditorSettings defaults{};
    return defaults;
}

/// @note 配列版と曖昧にならないよう、汎用版は配列を受けない (MSVC は部分順序で決め切らない)。
template <class T>
    requires(!std::is_array_v<T>)
bool SameValue(const T& a, const T& b)
{
    return a == b;
}

template <class T, std::size_t N>
bool SameValue(const T (&a)[N], const T (&b)[N])
{
    return std::equal(a, a + N, b);
}

template <class T>
    requires(!std::is_array_v<T>)
void AssignValue(T& target, const T& source)
{
    target = source;
}

template <class T, std::size_t N>
void AssignValue(T (&target)[N], const T (&source)[N])
{
    std::copy(source, source + N, target);
}

/// @brief 列挙値のコンボ。labels の並びが列挙子の値と一致していること。
template <class E, std::size_t N>
bool EnumCombo(E& value, const char* const (&labels)[N])
{
    const int current = std::clamp(static_cast<int>(value), 0, static_cast<int>(N) - 1);
    bool changed = false;
    if (ImGui::BeginCombo("##v", LOCT(labels[current]))) {
        for (int i = 0; i < static_cast<int>(N); ++i) {
            const bool selected = i == current;
            if (ImGui::Selectable(LOC(labels[i]), selected) && !selected) {
                value = static_cast<E>(i);
                changed = true;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

/// @brief TOML と同じ sRGB の 16 進表記で背景色を編集する。変更時のみ再量子化する。
bool EditSplashColor(core::SplashSettings& splash)
{
    const std::uint32_t rgb = splash.BackgroundRgb();
    float color[] = {
        static_cast<float>((rgb >> 16) & 0xffu) / 255.0f,
        static_cast<float>((rgb >> 8) & 0xffu) / 255.0f,
        static_cast<float>(rgb & 0xffu) / 255.0f,
    };
    if (!ImGui::ColorEdit3("##v", color, ImGuiColorEditFlags_DisplayHex)) {
        return false;
    }

    const auto byteValue = [](float component) {
        return static_cast<unsigned>(std::lround(std::clamp(component, 0.0f, 1.0f) * 255.0f));
    };
    char hex[8]{};
    std::snprintf(hex, sizeof(hex), "#%02X%02X%02X", byteValue(color[0]), byteValue(color[1]), byteValue(color[2]));
    splash.backgroundColor = hex;
    return true;
}

void StatusDot(ThemeColor color)
{
    ImGui::TextColored(EditorTheme::Color(color), "\xE2\x97\x8F");
    ImGui::SameLine();
}

/// @brief 取り消せない操作の確認。Open 済みのポップアップ id に対して描く。
/// @return 実行が選ばれたら true。
bool ConfirmPopup(const char* id, const char* message, const char* confirmLabel)
{
    bool confirmed = false;
    if (ImGui::BeginPopup(id)) {
        ImGui::TextUnformatted(message);
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::Danger));
        if (ImGui::Button(confirmLabel)) {
            confirmed = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::Button(LOC("Cancel"))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return confirmed;
}

std::string ImportPresetsDir(const EditorContext& ctx)
{
    const std::string root = asset::ProjectAssetsDirTextOrRelative(ctx.projectRoot);
    return util::path_util::ToUtf8(util::path_util::FromUtf8(root) / ".import_presets");
}

std::vector<ImportPresetEntry> LoadImportPresets(const std::string& presetsDir)
{
    std::vector<ImportPresetEntry> result;
    namespace fs = std::filesystem;
    const fs::path dir = util::path_util::FromUtf8(presetsDir);
    if (!util::file_io::Exists(dir)) {
        return result;
    }
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string ext = util::StringUtils::ToLower(
            util::path_util::ToUtf8(entry.path().extension()));
        if (ext != ".toml") {
            continue;
        }
        std::string text;
        if (!util::file_io::ReadText(util::path_util::ToUtf8(entry.path()), text)) {
            continue;
        }
        ImportPresetEntry p;
        p.name = util::path_util::ToUtf8(entry.path().stem());
        p.path = util::path_util::ToUtf8(entry.path());
        if (!ParseFbxImportPresetOptions(text, p.options)) {
            continue;
        }
        result.push_back(std::move(p));
    }
    std::sort(result.begin(), result.end(),
              [](const ImportPresetEntry& a, const ImportPresetEntry& b) { return a.name < b.name; });
    return result;
}

/// @note ランタイム側 (ProjectSettings::Load) が同じ規則で探す。ここが唯一の定義。
std::string InputActionsPath(const EditorContext& ctx)
{
    const std::string root = ctx.projectRoot.empty() ? "." : ctx.projectRoot;
    return util::path_util::ToUtf8(
        util::path_util::FromUtf8(root) / "ProjectSettings" / "Input.inputactions");
}

/// @brief バインド 1 件の行。
/// @return 削除が要求されたら true。
bool DrawBindingRow(const input::InputBinding& binding, int index, bool rebinding,
                    bool& outRebindRequested)
{
    ImGui::PushID(index);
    const float rowRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::Bullet();
    ImGui::SameLine();

    // 待機中の行を目立たせる。対象が分からないと別のバインドを潰す。
    if (rebinding) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("< Press an input... (Esc to cancel) >"));
    } else {
        ImGui::TextUnformatted(input::InputActionMap::DescribeBinding(binding).c_str());
    }

    const float buttons = ImGui::CalcTextSize(LOCT("Rebind")).x + ImGui::CalcTextSize(LOCT("Remove")).x
                        + ImGui::GetStyle().FramePadding.x * 4.0f + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine();
    ImGui::SetCursorPosX((std::max)(ImGui::GetCursorPosX(), rowRight - buttons));
    if (ImGui::SmallButton(LOC("Rebind"))) {
        outRebindRequested = true;
    }
    ImGui::SameLine();
    const bool removeRequested = ImGui::SmallButton(LOC("Remove"));

    ImGui::PopID();
    return removeRequested;
}

void DrawBindingList(const char* label, std::vector<input::InputBinding>& bindings,
                     const std::function<void(int)>& beginRebind,
                     const std::function<bool(int)>& isRebindTarget, bool& outDirty)
{
    ImGui::TextDisabled("%s", label);
    ImGui::Indent();

    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(bindings.size()); ++i) {
        bool rebindRequested = false;
        if (DrawBindingRow(bindings[static_cast<std::size_t>(i)], i, isRebindTarget(i), rebindRequested)) {
            removeIndex = i;
        }
        if (rebindRequested) {
            beginRebind(i);
        }
    }
    if (removeIndex >= 0) {
        bindings.erase(bindings.begin() + removeIndex);
        outDirty = true;
    }

    // 末尾に足してすぐ待機に入る。空のバインドを置いたままにすると «反応しない行» が残る。
    if (ImGui::SmallButton(LOC("+ Add Binding"))) {
        beginRebind(static_cast<int>(bindings.size()));
    }

    ImGui::Unindent();
}

std::string JoinNames(const std::vector<std::string>& names)
{
    std::string joined;
    for (const std::string& name : names) {
        joined += name;
        joined += ' ';
    }
    return joined;
}

/// @brief 新しい名前の入力欄と追加ボタンを 1 行で描く。
/// @param[in] inputId 入力欄の ImGui ID。
/// @param[in] hint 入力欄が空のときに出す説明。
/// @param[in] addLabel 追加ボタンのラベル。
/// @param[in,out] buffer 入力中の名前。
/// @param[in] size buffer のバイト数。
/// @return 名前が空でなく、追加ボタンか Enter で確定されたら true。
bool DrawNewNameInput(const char* inputId, const char* hint, const char* addLabel, char* buffer, std::size_t size)
{
    ImGui::Spacing();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    const bool submit = ImGui::InputTextWithHint(inputId, hint, buffer, size, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(buffer[0] == '\0');
    const bool add = (ImGui::SmallButton(addLabel) || submit) && buffer[0] != '\0';
    ImGui::EndDisabled();
    return add;
}

} ///< namespace

void ProjectSettingsPanel::OnRenderContent(EditorContext& ctx)
{
    const bool trackUndo = ctx.undoStack && ctx.undoStack->IsRecordingEnabled();
    if (!trackUndo) {
        m_undo.active  = false;
        m_undo.changed = false;
    }
    // 描く前の値を控える。Undo は «掴む前» の値へ戻す必要がある。
    const ProjectSettings beforeDraw = trackUndo ? ctx.projectSettings : ProjectSettings{};
    const ImGuiID activeBefore = ImGui::GetActiveID();
    const std::uint64_t generationBefore = m_editGeneration;

    DrawSidebar();
    ImGui::SameLine();

    ImGui::BeginChild("##ProjectSettingsContent", { 0.0f, 0.0f }, false);
    DrawSaveStatus(ctx);
    ImGui::Separator();
    ImGui::BeginChild("##ProjectSettingsScroll", { 0.0f, 0.0f }, false);
    DrawContent(ctx);
    ImGui::EndChild();
    ImGui::EndChild();

    if (trackUndo) {
        TrackUndo(ctx, beforeDraw, activeBefore, generationBefore);
    }
    FlushEditorPreferences(ctx);
    TickInputAutoSave(ctx);
}

void ProjectSettingsPanel::OnShutdown()
{
    if (!m_inputDirty || m_inputPath.empty()) {
        return;
    }
    if (!input::InputActionMap::SaveToFile(m_inputPath))
        FBZZ_LOG_ERROR("Input: failed to save %s on shutdown", m_inputPath.c_str());
    m_inputDirty = false;
}

void ProjectSettingsPanel::TrackUndo(EditorContext& ctx, const ProjectSettings& beforeDraw,
                                     ImGuiID activeBefore, std::uint64_t generationBefore)
{
    const ImGuiID activeAfter = ImGui::GetActiveID();
    const bool editedThisFrame = GImGui && GImGui->ActiveIdHasBeenEditedThisFrame;
    const bool structuralEdit = m_editGeneration != generationBefore;

    auto pushCommand = [&ctx](const ProjectSettings& before, const ProjectSettings& after) {
        // ProjectSettings に触れない編集 (検索欄・Input・Preferences) で空の履歴を積まない。
        if (before.ToToml() == after.ToToml()) {
            return;
        }
        if (auto command = CommitProjectSettingsEdit(ctx, before, after)) {
            ctx.undoStack->Push(std::move(command));
        }
    };

    if (structuralEdit) {
        pushCommand(beforeDraw, ctx.projectSettings);
        m_undo.active  = false;
        m_undo.changed = false;
    } else if (!m_undo.active && activeAfter != 0 && activeAfter != activeBefore) {
        m_undo.activeId = activeAfter;
        m_undo.before   = beforeDraw;
        m_undo.active   = true;
        m_undo.changed  = editedThisFrame;
    } else if (m_undo.active && activeAfter == m_undo.activeId) {
        m_undo.changed |= editedThisFrame;
    } else if (m_undo.active && activeAfter != m_undo.activeId) {
        if (m_undo.changed) {
            pushCommand(m_undo.before, ctx.projectSettings);
        }
        m_undo.active  = false;
        m_undo.changed = false;
    } else if (!m_undo.active && editedThisFrame && activeAfter == 0) {
        pushCommand(beforeDraw, ctx.projectSettings);
    }
}

void ProjectSettingsPanel::DrawSidebar()
{
    ImGui::BeginChild("##ProjectSettingsSidebar", { SidebarWidth(), 0.0f }, true);

    toolbar::SearchField("##search", "Search settings...", m_search, sizeof(m_search));
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip("%s", LOCT("Searches every section by name, description and value names (Ctrl+F)."));
    }
    ImGui::Spacing();

    auto entry = [this](Section section) {
        const SectionInfo& info = Info(section);
        const int hits = m_lastSectionMatches[static_cast<std::size_t>(section)];
        char label[160];
        if (Searching()) {
            std::snprintf(label, sizeof(label), "%s  (%d)###%s", LOCT(info.name), hits, info.name);
        } else {
            std::snprintf(label, sizeof(label), "%s###%s", LOCT(info.name), info.name);
        }

        const bool dim = Searching() && hits == 0;
        if (dim) {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
        }
        // 検索中に選ぶと検索を解いてそのセクションへ移る (結果一覧からの «ここへ行く»)。
        if (ImGui::Selectable(label, !Searching() && m_currentSection == section)) {
            m_currentSection = section;
            m_search[0] = '\0';
        }
        if (dim) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
            ImGui::SetTooltip("%s", LOCT(info.description));
        }
    };

    ImGui::TextDisabled("%s", LOCT("PROJECT"));
    for (int i = 0; i < static_cast<int>(Section::Editor); ++i) {
        entry(static_cast<Section>(i));
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("%s", LOCT("EDITOR"));
    entry(Section::Editor);

    ImGui::EndChild();
}

void ProjectSettingsPanel::DrawSaveStatus(EditorContext& ctx)
{
    const float lineRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    ImGui::AlignTextToFramePadding();
    ImGui::BeginGroup();

    const bool editorSide = !Searching()
        && (m_currentSection == Section::Editor || m_currentSection == Section::Import);
    const bool inputPage = !Searching() && m_currentSection == Section::Input;
    const char* tooltipPath = ctx.projectSettingsPath.c_str();

    if (editorSide) {
        StatusDot(m_editorPrefsDirty ? ThemeColor::Warning : ThemeColor::Success);
        ImGui::TextDisabled("%s", LOCT(m_editorPrefsDirty ? "Saving..." : "Saved automatically to editor_settings.toml"));
        tooltipPath = "Assets/EditorConfig/editor_settings.toml";
    } else if (inputPage) {
        tooltipPath = m_inputPath.c_str();
        switch (m_inputSaveState) {
        case InputSaveState::Saved:
            StatusDot(ThemeColor::Success);
            if (m_inputSavedClock.empty()) {
                widgets::NoteText(LOCT("Input bindings are saved"));
            } else {
                ImGui::TextDisabled("%s %s", LOCT("Input bindings saved at"), m_inputSavedClock.c_str());
            }
            break;
        case InputSaveState::Pending:
            StatusDot(ThemeColor::Warning);
            ImGui::TextUnformatted(LOCT(input::InputActionMap::IsRebinding()
                ? LOCT("Waiting for the rebind to finish before saving...") : LOCT("Saving...")));
            break;
        case InputSaveState::Failed:
            StatusDot(ThemeColor::Danger);
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", LOCT("Could not save Input.inputactions"));
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Retry"))) {
                m_inputDirty = true;
                m_inputSaveState = InputSaveState::Pending;
                m_inputIdle  = kInputSaveDelay;
            }
            break;
        }
    } else {
        switch (ctx.projectSettingsSaveState) {
        case EditorContext::SettingsSaveState::Saved:
            StatusDot(ThemeColor::Success);
            if (ctx.projectSettingsSavedClock.empty()) {
                ImGui::TextDisabled("%s", LOCT("All changes are saved"));
            } else {
                ImGui::TextDisabled("%s %s", LOCT("Saved at"), ctx.projectSettingsSavedClock.c_str());
            }
            break;
        case EditorContext::SettingsSaveState::Pending:
            StatusDot(ThemeColor::Warning);
            ImGui::TextUnformatted(LOCT("Saving..."));
            break;
        case EditorContext::SettingsSaveState::Failed:
            StatusDot(ThemeColor::Danger);
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", LOCT("Could not save ProjectSettings.toml"));
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Retry"))) {
                ctx.requests.Post(request::SaveProjectSettings{});
            }
            break;
        }
    }
    ImGui::EndGroup();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        ImGui::SetTooltip("%s\n%s", tooltipPath,
                          LOCT("Changes are saved automatically about a second after you stop editing."));

    // 既定値へ戻す操作は右クリックにしか無いので、存在をここで教える。
    const char* hint = LOCT("Right-click a value to reset it");
    const float hintX = lineRight - ImGui::CalcTextSize(hint).x;
    ImGui::SameLine();
    if (hintX > ImGui::GetCursorPosX()) {
        ImGui::SetCursorPosX(hintX);
        ImGui::TextDisabled("%s", hint);
    } else {
        ImGui::NewLine();
    }
}

void ProjectSettingsPanel::DrawContent(EditorContext& ctx)
{
    ImGui::Indent(kMarkerGutter);

    if (!Searching()) {
        m_drawingSection = m_currentSection;
        const SectionInfo& info = Info(m_currentSection);
        widgets::BeginHeadingFont(1.2f);
        ImGui::TextUnformatted(LOCT(info.name));
        widgets::EndHeadingFont();
        ImGui::TextDisabled("%s", LOCT(info.description));
        DrawSection(ctx, m_currentSection);
    } else {
        // 検索中はページ見出しを保留し、当たった行の直前で描く (FlushPendingHeaders)。
        m_matchCount = 0;
        m_sectionMatches.fill(0);
        for (int i = 0; i < static_cast<int>(Section::Count); ++i) {
            m_drawingSection = static_cast<Section>(i);
            const SectionInfo& info = Info(m_drawingSection);
            m_pendingPage  = true;
            m_pageMatched  = LabelHits(info.name, m_search) || ContainsCI(info.keywords, m_search);
            m_pendingGroup = nullptr;
            m_groupMatched = false;
            DrawSection(ctx, m_drawingSection);
            m_pendingPage = false;
            m_pageMatched = false;
        }
        m_lastSectionMatches = m_sectionMatches;
        if (m_matchCount == 0
            && widgets::EmptyState(nullptr, LOCT("No settings match"),
                                   LOCT("Try a different word, or clear the search."), LOC("Clear Search"))) {
            m_search[0] = '\0';
        }
    }

    ImGui::Unindent(kMarkerGutter);
}

void ProjectSettingsPanel::DrawSection(EditorContext& ctx, Section section)
{
    ImGui::PushID(static_cast<int>(section));
    m_editingProjectSettings = section != Section::Import && section != Section::Editor;
    auto& settings = ctx.projectSettings;
    switch (section) {
    case Section::Application:
        DrawApplication(ctx, settings);
        break;
    case Section::Player:
        DrawPlayer(ctx, settings.splash);
        break;
    case Section::Graphics:
        DrawGraphics(ctx, settings);
        break;
    case Section::Physics:
        DrawPhysics(settings);
        break;
    case Section::Input:
        DrawInput(ctx);
        break;
    case Section::Audio:
        DrawAudio(settings);
        break;
    case Section::TagsAndLayers:
        DrawTagsAndLayers(settings);
        break;
    case Section::Import:
        DrawImport(ctx);
        break;
    case Section::Editor:
        DrawEditorPreferences(ctx);
        break;
    case Section::Count:
        break;
    }
    EndGroup();
    m_editingProjectSettings = true;
    ImGui::PopID();
}

bool ProjectSettingsPanel::Matches(const char* label, const char* keywords)
{
    if (!Searching()) {
        return true;
    }
    const bool hit = m_pageMatched || m_groupMatched
                  || LabelHits(label, m_search) || ContainsCI(keywords, m_search);
    if (!hit) {
        return false;
    }
    FlushPendingHeaders();
    ++m_matchCount;
    ++m_sectionMatches[static_cast<std::size_t>(m_drawingSection)];
    return true;
}

bool ProjectSettingsPanel::BeginGroup(const char* label, bool defaultOpen, const char* keywords)
{
    if (Searching()) {
        m_pendingGroup = label;
        m_groupMatched = LabelHits(label, m_search) || ContainsCI(keywords, m_search);
        return true;
    }
    ImGui::Spacing();
    return ImGui::CollapsingHeader(LOC(label), defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0);
}

void ProjectSettingsPanel::EndGroup()
{
    m_pendingGroup = nullptr;
    m_groupMatched = false;
}

void ProjectSettingsPanel::FlushPendingHeaders()
{
    if (m_pendingPage) {
        m_pendingPage = false;
        const SectionInfo& info = Info(m_drawingSection);
        if (m_matchCount > 0) {
            ImGui::Spacing();
            ImGui::Spacing();
        }
        widgets::BeginHeadingFont(1.2f);
        ImGui::TextUnformatted(LOCT(info.name));
        widgets::EndHeadingFont();
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Open"))) {
            m_currentSection = m_drawingSection;
            m_search[0] = '\0';
        }
        ImGui::Separator();
    }
    if (m_pendingGroup) {
        ImGui::SeparatorText(LOC(m_pendingGroup));
        m_pendingGroup = nullptr;
    }
}

template <class T, class Draw>
bool ProjectSettingsPanel::Field(const char* label, T& value, const T* def, const char* tooltip, Draw&& draw)
{
    if (!Matches(label, tooltip)) {
        return false;
    }

    const bool modified = def != nullptr && !SameValue(value, *def);
    const float markerX = ImGui::GetCursorScreenPos().x - kMarkerGutter + 1.0f;

    const widgets::PropertyRowScope row = widgets::BeginPropertyField(LOCT(label));
    bool changed = draw();
    if (tooltip != nullptr && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", tooltip);
    }
    if (def != nullptr && ImGui::BeginPopupContextItem("##fieldMenu")) {
        if (ImGui::MenuItem(LOC("Reset to Default"), nullptr, false, modified)) {
            AssignValue(value, *def);
            changed = true;
            MarkStructuralEdit();
        }
        ImGui::EndPopup();
    }
    widgets::EndPropertyField(row);

    // 既定値から変えた行だけ左端に印を付ける。«どこを触ったか» を一覧で拾えるようにする。
    if (modified) {
        const float bottom = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y;
        ImGui::GetWindowDrawList()->AddRectFilled(
            { markerX, row.top }, { markerX + 3.0f, bottom },
            EditorTheme::ColorU32(ThemeColor::Accent), 1.5f);
        if (ImGui::IsMouseHoveringRect({ markerX - 2.0f, row.top }, { markerX + 5.0f, bottom })) {
            ImGui::SetTooltip("%s", LOCT("Changed from the default. Right-click the value to reset it."));
        }
    }

    if (changed && !m_editingProjectSettings) {
        m_editorPrefsDirty = true;
    }
    return changed;
}

void ProjectSettingsPanel::InfoRow(const char* label, const char* text)
{
    if (!Matches(label)) {
        return;
    }
    const widgets::PropertyRowScope row = widgets::BeginPropertyField(LOCT(label));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", text);
    widgets::EndPropertyField(row);
}

void ProjectSettingsPanel::MarkStructuralEdit()
{
    if (m_editingProjectSettings) {
        ++m_editGeneration;
    } else {
        m_editorPrefsDirty = true;
    }
}

void ProjectSettingsPanel::FlushEditorPreferences(EditorContext& ctx)
{
    // ドラッグ中に毎フレーム editor_settings.toml を書かない。手を離してから 1 回。
    if (!m_editorPrefsDirty || ImGui::IsAnyItemActive()) {
        return;
    }
    m_editorPrefsDirty = false;
    ctx.requests.Post(request::SaveEditorSettings{});
}

void ProjectSettingsPanel::TickInputAutoSave(EditorContext& ctx)
{
    if (m_inputPath.empty()) {
        m_inputPath = InputActionsPath(ctx);
    }

    // リバインドはパネルの外 (入力の到着) で確定するので、待機が明けた瞬間を変更として数える。
    const bool rebinding = input::InputActionMap::IsRebinding();
    if (m_wasRebinding && !rebinding) {
        m_inputDirty = true;
        m_inputIdle  = 0.0f;
    }
    m_wasRebinding = rebinding;
    if (!m_inputDirty) {
        return;
    }
    if (m_inputSaveState == InputSaveState::Failed && m_inputIdle >= kInputSaveDelay) {
        return;
    }

    m_inputSaveState = InputSaveState::Pending;
    m_inputIdle += ImGui::GetIO().DeltaTime;
    // 待機の途中でファイルへ落とすと、次の起動が壊れたバインドで立ち上がる。
    if (rebinding || ImGui::IsAnyItemActive() || m_inputIdle < kInputSaveDelay) {
        return;
    }

    if (input::InputActionMap::SaveToFile(m_inputPath)) {
        m_inputDirty = false;
        m_inputSaveState  = InputSaveState::Saved;
        m_inputSavedClock = LocalClockNow();
    } else {
        m_inputSaveState = InputSaveState::Failed;
        FBZZ_LOG_ERROR("Input: failed to save %s", m_inputPath.c_str());
    }
}

void ProjectSettingsPanel::DrawApplication(EditorContext& ctx, ProjectSettings& settings)
{
    const ProjectSettings& d = ProjectDefaults();

    if (BeginGroup("Frame Rate")) {
        if (Field("Target FPS", settings.app.targetFps, &d.app.targetFps,
                  LOCT("Upper limit of updates per second. 0 is unlimited (also affects Editor drawing)"),
                  [&] { return ImGui::DragInt("##v", &settings.app.targetFps, 1.0f, 0, 360, "%d fps"); })) {
            Time::targetFps = settings.app.targetFps;
        }
    }
    EndGroup();

    if (BeginGroup("Scenes")) {
        Field("Default Scene", settings.game.project.defaultScene, &d.game.project.defaultScene,
              LOCT("The project's default scene. A path relative to Assets"),
              [&] { return widgets::AssetPathField("##v", settings.game.project.defaultScene, ".scene", ctx.projectRoot); });
        Field("Start Scene", settings.game.runtime.startScene, &d.game.runtime.startScene,
              LOCT("The scene loaded first at runtime. A path relative to Assets"),
              [&] { return widgets::AssetPathField("##v", settings.game.runtime.startScene, ".scene", ctx.projectRoot); });
    }
    EndGroup();

    if (BeginGroup("Screen")) {
        Field("Width", settings.screen.width, &d.screen.width, LOCT("Screen width [px]"),
              [&] { return ImGui::DragInt("##v", &settings.screen.width, 1.0f, 1, 7680, "%d px"); });
        Field("Height", settings.screen.height, &d.screen.height, LOCT("Screen height [px]"),
              [&] { return ImGui::DragInt("##v", &settings.screen.height, 1.0f, 1, 4320, "%d px"); });
    }
    EndGroup();

    if (BeginGroup("Cursor", false)) {
        DrawCursor(ctx, settings.cursor);
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawPlayer(EditorContext& ctx, core::SplashSettings& splash)
{
    if (!BeginGroup("Splash Screen", true, "logo loading ロゴ ロード")) {
        return;
    }
    const auto& defaults = ProjectDefaults().splash;
    Field("Enabled", splash.enabled, &defaults.enabled, nullptr,
          [&] { return ImGui::Checkbox("##v", &splash.enabled); });

    // 起動処理はアセット索引より先に画像を読む。GUID や変換後のテクスチャを渡さない。
    ImGui::BeginDisabled(!splash.enabled);
    Field("Background Color", splash.backgroundColor, &defaults.backgroundColor, nullptr,
          [&] { return EditSplashColor(splash); });
    const auto imageField = [&](const char* label, std::string& path, const std::string& defaultPath) {
        if (Field(label, path, &defaultPath, LOCT("Choose a PNG, JPEG or BMP under Assets/Textures/."), [&] {
                std::string candidate = path;
                if (!widgets::TextureSlotField("##v", candidate, ".png,.jpg,.jpeg,.bmp", ctx.projectRoot)) {
                    return false;
                }
                if (!core::SplashSettings::IsValidImagePath(candidate)) {
                    return false;
                }
                path = std::move(candidate);
                return true;
            })) {
            // ピッカーの決定やドロップはアクティブな入力欄がないフレームにも届く。
            MarkStructuralEdit();
        }
    };
    imageField("Background Image", splash.backgroundImage, defaults.backgroundImage);
    imageField("Logo", splash.logo, defaults.logo);
    Field("Show Engine Logo", splash.showEngineLogo, &defaults.showEngineLogo, nullptr,
          [&] { return ImGui::Checkbox("##v", &splash.showEngineLogo); });

    // 所要時間を直接入力しても、保存時とプレビュー時の上限を一致させる。
    const char* const indicators[] = { LOCT("None"), LOCT("Spinner"), LOCT("Bar") };
    Field("Loading Indicator", splash.indicator, &defaults.indicator, nullptr,
          [&] { return EnumCombo(splash.indicator, indicators); });
    Field("Minimum Duration", splash.minimumDuration, &defaults.minimumDuration,
          LOCT("Set to zero to start as soon as the game is ready. Ignored during Standalone Play."), [&] {
              return ImGui::DragFloat("##v", &splash.minimumDuration, 0.05f, 0.0f,
                  core::SplashSettings::MAX_MINIMUM_DURATION, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
          });
    Field("Fade Duration", splash.fadeDuration, &defaults.fadeDuration, nullptr, [&] {
        return ImGui::DragFloat("##v", &splash.fadeDuration, 0.01f, 0.0f,
            core::SplashSettings::MAX_FADE_DURATION, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
    });
    ImGui::EndDisabled();

    // プレビューは保存やゲームの実行を伴わない。
    if (Matches("Preview Splash Screen")) {
        constexpr auto PREVIEW = "project.settings.preview_splash";
        ImGui::Spacing();
        ImGui::BeginDisabled(!CanInvokeOperator(ctx, PREVIEW));
        if (ImGui::Button(LOC("Preview Splash Screen"))) {
            m_splashPreviewFailed = !InvokeOperator(ctx, PREVIEW).ok;
        }
        ImGui::EndDisabled();
        if (m_splashPreviewFailed) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Could not open the splash screen preview."));
        }
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawCursor(EditorContext& ctx, CursorAppearance& cursor)
{
    // 拘束と表示はここに無い。«その画面が今どう遊ばれているか» で決まり、スクリプトが cursor.Push で名乗る。
    const CursorAppearance& d = ProjectDefaults().cursor;
    Field("Hardware Cursor", cursor.hardwareCursor, &d.hardwareCursor,
          LOCT("Replaces the OS cursor picture with the image below. When removed, it is always the default arrow (e.g. when you draw it yourself in the UI)"),
          [&] { return ImGui::Checkbox("##v", &cursor.hardwareCursor); });

    if (!cursor.hardwareCursor) {
        ImGui::BeginDisabled();
    }
    for (std::size_t i = 0; i < core::kCursorShapeCount; ++i) {
        const auto shape = static_cast<core::CursorShape>(i);
        const char* name = core::ToString(shape);
        if (!Matches(name, "cursor image hotspot カーソル 画像")) {
            continue;
        }

        ImGui::PushID(static_cast<int>(i));
        auto& entry = cursor.shapes[i];
        const widgets::PropertyRowScope row = widgets::BeginPropertyField(name);
        if (widgets::AssetPathField("##v", entry.path, ".png,.tga,.bmp", ctx.projectRoot)) {
            MarkStructuralEdit();
        }
        widgets::EndPropertyField(row);

        if (!entry.path.empty()) {
            float hotspot[2] = { entry.hotspotX, entry.hotspotY };
            const widgets::PropertyRowScope hotspotRow = widgets::BeginPropertyField(LOCT("Hotspot"));
            if (ImGui::DragFloat2("##v", hotspot, 1.0f, 0.0f, 4096.0f, "%.0f px")) {
                entry.hotspotX = hotspot[0];
                entry.hotspotY = hotspot[1];
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(LOCT("Pixels from the image's top-left to the \"actual pointing point\". The tip for an arrow, the center for a crosshair"));
            }
            widgets::EndPropertyField(hotspotRow);
        }
        ImGui::PopID();
    }
    if (!cursor.hardwareCursor) {
        ImGui::EndDisabled();
    }

    // 編集中に反映しない。Editor ではウィンドウ全体のカーソルが変わり、パネルの上でもゲームの絵が出る。
    if (!Searching()) {
        widgets::NoteText(LOCT("Images are loaded when Play starts."));
    }
}

void ProjectSettingsPanel::DrawPipelineAsset(EditorContext& ctx)
{
    if (!BeginGroup("Render Pipeline Asset", true, "quality asset pipeline 品質 アセット")) {
        EndGroup();
        return;
    }
    const bool playing = ctx.playMode && !ctx.playMode->IsInEditor();
    ImGui::BeginDisabled(playing);
    auto& settings = ctx.projectSettings;
    renderer::RenderSettings resolved;
    bool valid = asset::ResolveRenderPipelineSettings(settings.render,
        settings.renderPipelineAssetPath, resolved);
    std::string reference = asset::DecodeGuidRef(settings.renderPipelineAssetPath);
    if (Field("Default Pipeline Asset", reference, static_cast<const std::string*>(nullptr),
        "RenderPipelineAsset (.fzdata)", [&] {
            return widgets::AssetPathField("##v", reference, ".fzdata", ctx.projectRoot);
        })) {
        if (reference.empty() && valid) {
            settings.render = resolved;
        }
        settings.renderPipelineAssetPath = asset::EncodeGuidRef(reference);
        valid = asset::ResolveRenderPipelineSettings(settings.render,
            settings.renderPipelineAssetPath, resolved);
        m_pipelineAssetError.clear();
        MarkStructuralEdit();
    }
    if (Matches("Pipeline Asset Actions", "create export detach inspect asset アセット 保存")) {
        if (ImGui::SmallButton(LOC("Save as Pipeline Asset..."))) {
            std::string destination;
            if (FileDialog::SaveFile(nullptr, {{"Render Pipeline Asset", "*.fzdata"}}, destination)) {
                std::error_code error;
                auto absolute = util::path_util::FromUtf8(destination);
                absolute.replace_extension(".fzdata");
                const auto assetsRoot = std::filesystem::weakly_canonical(
                    asset::ProjectAssetsDirPath(util::path_util::FromUtf8(ctx.projectRoot)), error);
                const auto canonical = error ? std::filesystem::path{}
                    : std::filesystem::weakly_canonical(absolute, error);
                const auto relative = error ? std::filesystem::path{} : canonical.lexically_relative(assetsRoot);
                const bool insideAssets = !relative.empty() && !relative.is_absolute()
                    && *relative.begin() != ".." && relative.extension() == ".fzdata";
                if (!insideAssets) {
                    m_pipelineAssetError = LOCT("Destination must be inside this project's Assets directory.");
                } else {
                    const std::string assetPath = "Assets/" + util::path_util::ToUtf8(relative);
                    if (asset::CreateRenderPipelineAsset(assetPath, resolved)) {
                        const std::string diskPath = util::path_util::ToUtf8(canonical);
                        (void)asset::AssetDatabase::GuidFromPath(diskPath);
                        settings.renderPipelineAssetPath = asset::EncodeGuidRef(assetPath);
                        valid = asset::ResolveRenderPipelineSettings(settings.render,
                            settings.renderPipelineAssetPath, resolved);
                        ctx.requests.Post(request::RefreshAssetBrowser{});
                        SelectAsset(ctx, diskPath);
                        m_pipelineAssetError.clear();
                        MarkStructuralEdit();
                    } else {
                        m_pipelineAssetError = LOCT("Asset creation failed. Existing files are not replaced.");
                    }
                }
            }
        }
        if (!settings.renderPipelineAssetPath.empty()) {
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Inspect Asset"))) {
                SelectAsset(ctx, asset::AssetManager::ResolveAssetPath(settings.renderPipelineAssetPath));
            }
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Detach Asset"))) {
                if (valid) {
                    settings.render = resolved;
                }
                settings.renderPipelineAssetPath.clear();
                valid = false;
                m_pipelineAssetError.clear();
                MarkStructuralEdit();
            }
        }
    }
    ImGui::EndDisabled();
    if (!Searching()) {
        if (!m_pipelineAssetError.empty()) {
            widgets::TextWrapped("%s", m_pipelineAssetError.c_str());
        } else if (!settings.renderPipelineAssetPath.empty() && !valid) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Invalid pipeline asset: inline fallback active"));
        } else {
            ImGui::TextDisabled("%s", valid ? LOCT("Pipeline asset active") : LOCT("Inline settings active"));
        }
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawGraphics(EditorContext& ctx, ProjectSettings& settings)
{
    renderer::RenderSettings& inlineRender = settings.render;
    DrawPipelineAsset(ctx);
    renderer::RenderSettings resolved;
    const bool assigned = asset::ResolveRenderPipelineSettings(inlineRender,
        ctx.projectSettings.renderPipelineAssetPath, resolved);
    auto& render = assigned ? resolved : inlineRender;
    const bool playing = ctx.playMode && !ctx.playMode->IsInEditor();
    const renderer::RenderSettings& d = ProjectDefaults().render;

    if (BeginGroup("Rendering")) {
        ImGui::BeginDisabled(assigned || playing);
        static const char* const kRenderModes[] = { "Raster", "Hybrid", "Path Tracing" };
        static const char* const kPathProfiles[] = { "Reference", "Game" };
        const bool developerMode = core::DeveloperMode::IsEnabled();
        ImGui::BeginDisabled(!developerMode);
        Field("Render Mode", render.modeRequest.mode, &d.modeRequest.mode,
              LOCT("Requested rendering configuration. If the supported GPU, scene, and render passes are not all available, Raster is used. The request is saved"),
              [&] { return EnumCombo(render.modeRequest.mode, kRenderModes); });
        if (render.modeRequest.mode == renderer::RenderMode::HYBRID) {
            Field("Ray Traced Shadows", render.modeRequest.rayShadow, &d.modeRequest.rayShadow,
                  LOCT("Request to replace shadows with RT. If unsupported, ShadowMap is used"),
                  [&] { return ImGui::Checkbox("##v", &render.modeRequest.rayShadow); });
            Field("Ray Traced Reflections", render.modeRequest.rayReflection, &d.modeRequest.rayReflection,
                  LOCT("Request RT supplement for reflections. If unsupported, existing reflections are used"),
                  [&] { return ImGui::Checkbox("##v", &render.modeRequest.rayReflection); });
            Field("Ray Traced Diffuse GI", render.modeRequest.rayDiffuseGi, &d.modeRequest.rayDiffuseGi,
                  LOCT("Request to replace diffuse indirect light with RT. If unsupported, existing ambient light is used"),
                  [&] { return ImGui::Checkbox("##v", &render.modeRequest.rayDiffuseGi); });
        }
        if (render.modeRequest.mode == renderer::RenderMode::PATH_TRACING) {
            Field("Path Profile", render.modeRequest.pathProfile, &d.modeRequest.pathProfile,
                  LOCT("Reference generates a reference image with camera rays; Game requests lighting computed from Deferred surfaces"),
                  [&] { return EnumCombo(render.modeRequest.pathProfile, kPathProfiles); });
        }
        ImGui::EndDisabled();
        if (!developerMode && !Searching()) {
            widgets::TextWrapped(LOCT("RT is an experimental feature limited to DeveloperMode. Launch with --developer. The saved request is kept, and Raster is used on normal launch."));
        }
        if (!Searching() && ctx.resources) {
            for (const auto target : { scene::UIRenderTargetView::GameViewport,
                                       scene::UIRenderTargetView::SceneViewport }) {
                const auto* view = ctx.resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>().FindView(static_cast<uint32_t>(target) + 1u);
                if (!view || !view->output.IsValid() || view->nativeWidth == 0 || view->nativeHeight == 0) {
                    continue;
                }
                const auto& plan = view->renderPlan;
                const auto modeLabel = [&](renderer::RenderMode mode) {
                    const auto index = static_cast<uint32_t>(mode);
                    return index < 3u ? kRenderModes[index] : "Invalid";
                };
                ImGui::TextDisabled(LOCT("%s Final render: %s -> %s (%u x %u)"),
                    target == scene::UIRenderTargetView::GameViewport ? LOCT("Game View") : LOCT("Scene View"),
                    modeLabel(plan.requestedMode), plan.IsValid() ? modeLabel(plan.effectiveMode) : LOCT("Not renderable"),
                    view->width, view->height);
                if (plan.fallbackReason != renderer::RenderPlanReason::NONE) {
                    widgets::TextWrapped("%s", LOCT(renderer::DescribeRenderPlanReason(plan.fallbackReason)));
                }
                if (!plan.IsValid()) {
                    widgets::TextWrapped("%s", LOCT(renderer::DescribeRenderPlanReason(plan.failureReason)));
                }
            }
        }
        static const char* const kPipelines[] = { "Forward", "Deferred", "Forward+", "Deferred+" };
        Field("Pipeline", render.plan.pipeline, &d.plan.pipeline,
              LOCT("Render path. Those with + thin out lights by cluster splitting (for scenes with many lights)"),
              [&] { return EnumCombo(render.plan.pipeline, kPipelines); });

        // 効かない設定は選んだ Pipeline の真下に出す。原因がここなので、Volume 側に出しても直し方が分からない。
        if (!Searching()) {
            if (const auto inert = renderer::CollectInertSettings(render); !inert.empty()) {
                const ImVec4 warn = EditorTheme::Color(ThemeColor::Warning);
                ImGui::TextColored(warn, "%s (%d)", LOCT("Settings ignored by this pipeline"),
                                   static_cast<int>(inert.size()));
                ImGui::Indent();
                for (const renderer::InertSetting& issue : inert) {
                    ImGui::TextColored(warn, "%s", issue.label);
                    ImGui::Indent();
                    ImGui::TextDisabled("%s", LOCT(issue.reason));
                    if (issue.remedy) {
                        ImGui::TextDisabled("-> %s", LOCT(issue.remedy));
                    }
                    ImGui::Unindent();
                }
                ImGui::Unindent();
                ImGui::Spacing();
            }
        }

        const bool clustered = render.plan.pipeline == renderer::RenderingPipeline::ForwardPlus
                            || render.plan.pipeline == renderer::RenderingPipeline::DeferredPlus;
        if (clustered) {
            Field("Clustered Lights", render.clustered.enabled, &d.clustered.enabled,
                  LOCT("Assigns lights to frustum clusters and evaluates only nearby lights per pixel"),
                  [&] { return ImGui::Checkbox("##v", &render.clustered.enabled); });
            if (render.clustered.enabled) {
                Field("Many Lights", render.clustered.manyLights, &d.clustered.manyLights,
                      LOCT("Picks important lights with probability and limits the lighting evaluations per pixel"),
                      [&] { return ImGui::Checkbox("##v", &render.clustered.manyLights); });
                if (render.clustered.manyLights) {
                    Field("Light Samples", render.clustered.manyLightSamples, &d.clustered.manyLightSamples,
                          LOCT("1 to 32. Raising it reduces lighting noise. Tune together with TAA"),
                          [&] { return ImGui::SliderInt("##v", &render.clustered.manyLightSamples, 1, 32); });
                }
                Field("Cluster Distance", render.clustered.maxDistance, &d.clustered.maxDistance,
                      LOCT("Maximum distance to place clusters. Lights farther than this are not assigned"),
                      [&] { return ImGui::DragFloat("##v", &render.clustered.maxDistance, 1.0f, 1.0f, 10000.0f, "%.0f m"); });
            }
        }

        Field("Particle Budget", render.particles.budgetEnabled, &d.particles.budgetEnabled,
              LOCT("Caps the total number of particles on screen"),
              [&] { return ImGui::Checkbox("##v", &render.particles.budgetEnabled); });
        if (render.particles.budgetEnabled)
            Field("Particle Budget Count", render.particles.budget, &d.particles.budget, LOCT("Upper limit of particles"),
                  [&] { return ImGui::DragInt("##v", &render.particles.budget, 100.0f, 0, 1000000); });
        ImGui::EndDisabled();
    }
    EndGroup();

    if (BeginGroup("Shadows")) {
        ImGui::BeginDisabled(assigned || playing);
        DrawShadows(render);
        ImGui::EndDisabled();
    }
    EndGroup();

    if (BeginGroup("Player Options Preview", false, "brightness render scale 明るさ 解像度")) {
        ImGui::BeginDisabled(playing);
        DrawPlayerOptionsPreview(ctx, inlineRender);
        ImGui::EndDisabled();
    }
    EndGroup();

    if (BeginGroup("Debug Overlays", false)) {
        DrawDebugOverlays(settings);
    }
    EndGroup();

    // Bloom / SSR / TAA などの «ルック» は場所ごとに変わるので、所有者は Post Process Volume に一本化してある。
    if (!Searching()) {
        ImGui::Spacing();
        widgets::NoteText(LOCT("Post processing is configured per area with a Post Process Volume and a Post Process Profile (.fzdata)."));
    }
}

void ProjectSettingsPanel::DrawShadows(renderer::RenderSettings& render)
{
    const renderer::ShadowSettings& d = ProjectDefaults().render.shadow;
    Field("Shadows", render.shadow.enabled, &ProjectDefaults().render.shadow.enabled,
          LOCT("Draws shadows of the sun (Directional Light)"),
          [&] { return ImGui::Checkbox("##v", &render.shadow.enabled); });
    if (!render.shadow.enabled) {
        return;
    }

    static const uint32_t kResValues[] = { 512u, 1024u, 2048u, 4096u, 8192u };
    static const char* const kResLabels[] = { "512", "1024", "2048", "4096", "8192" };
    Field("Atlas Resolution", render.shadow.mapResolution, &d.mapResolution,
          LOCT("Resolution of the single atlas shared by all cascades. With 2 or more splits it is divided into 2x2 tiles, so one cascade is this value / 2"),
          [&] {
              int index = 3;
              for (int i = 0; i < 5; ++i)
                  if (kResValues[i] == render.shadow.mapResolution) {
                      index = i;
                  }
              if (!EnumCombo(index, kResLabels)) {
                  return false;
              }
              render.shadow.mapResolution = kResValues[index];
              return true;
          });
    Field("Shadow Distance", render.shadow.autoFitDistance, &d.autoFitDistance,
          LOCT("Maximum distance when the Directional Light's Shadow Distance Override is 0 [m]. The overall range of the cascade split"),
          [&] { return ImGui::DragFloat("##v", &render.shadow.autoFitDistance, 1.0f, 5.0f, 2000.0f, "%.0f m"); });

    static const char* const kCascadeLabels[] = { "1 (single)", "2", "3", "4" };
    Field("Cascades", render.shadow.cascadeCount, &d.cascadeCount,
          LOCT("Splits the frustum by distance and assigns one tile to a narrower range the nearer it is. Raises only near-field density at the same resolution"),
          [&] {
              int index = std::clamp(render.shadow.cascadeCount, 1, renderer::kMaxShadowCascades) - 1;
              if (!EnumCombo(index, kCascadeLabels)) {
                  return false;
              }
              render.shadow.cascadeCount = index + 1;
              return true;
          });

    if (render.shadow.cascadeCount > 1) {
        Field("Split Lambda", render.shadow.cascadeSplitLambda, &d.cascadeSplitLambda,
              LOCT("0 = even split / 1 = logarithmic split. The higher it is, the narrower (finer) the nearer cascades"),
              [&] { return ImGui::SliderFloat("##v", &render.shadow.cascadeSplitLambda, 0.0f, 1.0f, "%.2f"); });
        Field("Cascade Blend", render.shadow.cascadeBlend, &d.cascadeBlend,
              LOCT("Crossfade width at cascade boundaries"),
              [&] { return ImGui::SliderFloat("##v", &render.shadow.cascadeBlend, 0.0f, 0.5f, "%.2f"); });
    }

    // 解像度を上げるより分割数や距離を変える方が効くことが多い。それはこの表を見ないと判断できない。
    if (Matches("Cascade Texel Density", "cascade texel テクセル 密度")) {
        const int      count    = std::clamp(render.shadow.cascadeCount, 1, renderer::kMaxShadowCascades);
        const uint32_t tileSize = (std::max)(render.shadow.mapResolution / (count > 1 ? 2u : 1u), 1u);
        const float    nearZ    = 0.1f;
        const float    lambda   = std::clamp(render.shadow.cascadeSplitLambda, 0.0f, 1.0f);
        const float    distance = (std::max)(render.shadow.autoFitDistance, 1.0f);
        // ComputeFrustumSliceSphere と同じ係数 (fovY 60 / aspect 16:9 の代表値)。
        constexpr float kSphereFactor = 1.177f;

        const widgets::PropertyRowScope row = widgets::BeginPropertyField(LOCT("Cascade Texel Density"));
        ImGui::BeginGroup();
        float sliceNear = nearZ;
        for (int i = 0; i < count; ++i) {
            const float ratio    = static_cast<float>(i + 1) / static_cast<float>(count);
            const float logSplit = nearZ * std::pow(distance / nearZ, ratio);
            const float uniform  = nearZ + (distance - nearZ) * ratio;
            const float sliceFar = (i == count - 1) ? distance : (lambda * logSplit + (1.0f - lambda) * uniform);
            const float texelCm  = (sliceFar * kSphereFactor * 2.0f) / static_cast<float>(tileSize) * 100.0f;
            ImGui::TextDisabled(LOCT("#%d  %.1f-%.1f m   1 texel = %.1f cm"), i, sliceNear, sliceFar, texelCm);
            sliceNear = sliceFar;
        }
        ImGui::EndGroup();
        widgets::EndPropertyField(row);
    }

    static const char* const kPcfLabels[] = { "0 (hard)", "1 (3x3)", "2 (5x5)", "3 (7x7)" };
    Field("PCF Radius", render.shadow.pcfRadius, &d.pcfRadius, LOCT("Blur width of shadow edges"),
          [&] {
              int index = std::clamp(render.shadow.pcfRadius, 0, 3);
              if (!EnumCombo(index, kPcfLabels)) {
                  return false;
              }
              render.shadow.pcfRadius = index;
              return true;
          });
    Field("PCSS", render.shadow.pcssEnabled, &d.pcssEnabled,
          LOCT("Percentage Closer Soft Shadows. The farther from the occluder, the wider the shadow edge"),
          [&] { return ImGui::Checkbox("##v", &render.shadow.pcssEnabled); });
    if (render.shadow.pcssEnabled) {
        Field("PCSS Light Radius", render.shadow.pcssLightRadius, &d.pcssLightRadius,
              LOCT("Radius of the virtual light source (world units). Larger is softer"),
              [&] { return ImGui::DragFloat("##v", &render.shadow.pcssLightRadius, 0.1f, 0.0f, 50.0f, "%.2f"); });
    }
}

void ProjectSettingsPanel::DrawPlayerOptionsPreview(EditorContext& ctx, renderer::RenderSettings& render)
{
    // 保存されない値を出すのは、効きを Play + スクリプト無しで目で確かめるため。
    if (!Searching()) {
        widgets::NoteText(LOCT("Values owned by the in-game Options screen. Changes here are not saved."));
    }

    Field("Brightness", render.display.brightness, static_cast<const float*>(nullptr),
          LOCT("Option screen brightness. For checking; not saved"),
          [&] { return ImGui::SliderFloat("##v", &render.display.brightness, 0.1f, 4.0f, "%.2f"); });

    // 描画スケールは値が変わるたびに中間 RT を作り直す。ドラッグ中は draft に溜め、離した時点で 1 回だけ反映する。
    if (!m_renderScaleDragging) {
        m_renderScaleDraft = render.display.renderScale;
    }
    Field("Render Scale", m_renderScaleDraft, static_cast<const float*>(nullptr),
          LOCT("Multiplier of the internal resolution. For checking; not saved"),
          [&] {
              ImGui::SliderFloat("##v", &m_renderScaleDraft, renderer::kMinRenderScale, renderer::kMaxRenderScale, "%.2f");
              m_renderScaleDragging = ImGui::IsItemActive();
              if (!ImGui::IsItemDeactivatedAfterEdit()) {
                  return false;
              }
              render.display.renderScale = m_renderScaleDraft;
              return true;
          });

    uint32_t internalWidth = 0, internalHeight = 0;
    renderer::ResolveRenderResolution(
        static_cast<uint32_t>((std::max)(ctx.viewportWidth, 1.0f)),
        static_cast<uint32_t>((std::max)(ctx.viewportHeight, 1.0f)),
        m_renderScaleDraft, internalWidth, internalHeight);
    char resolution[64];
    std::snprintf(resolution, sizeof(resolution), "%.0fx%.0f -> %ux%u",
                  ctx.viewportWidth, ctx.viewportHeight, internalWidth, internalHeight);
    InfoRow("Scene View Resolution", resolution);
}

void ProjectSettingsPanel::DrawDebugOverlays(ProjectSettings& settings)
{
    renderer::RenderSettings& render = settings.render;
    scene::DebugViewSettings& debugView = settings.debugView;
    const renderer::RenderSettings& d = ProjectDefaults().render;
    const scene::DebugViewSettings& dv = ProjectDefaults().debugView;
    auto toggle = [&]<typename Section>(const char* label, bool Section::* member, const char* tooltip) {
        Section& section = renderer::FindSettingsSection<Section>(render);
        const Section& defaults = renderer::FindSettingsSection<Section>(d);
        Field(label, section.*member, &(defaults.*member), tooltip,
              [&] { return ImGui::Checkbox("##v", &(section.*member)); });
    };
    auto debugToggle = [&](const char* label, bool scene::DebugViewSettings::* member, const char* tooltip) {
        Field(label, debugView.*member, &(dv.*member), tooltip,
              [&] { return ImGui::Checkbox("##v", &(debugView.*member)); });
    };
    debugToggle("Colliders",         &scene::DebugViewSettings::showColliders,
           LOCT("Draws Collider shapes as wireframes. Green = static / yellow = moving rigid body / dark yellow = asleep / purple = trigger"));
    debugToggle("Terrain Collision", &scene::DebugViewSettings::showTerrainCollision, LOCT("Draws the terrain collision shape"));
    debugToggle("NavMesh",           &scene::DebugViewSettings::showNavMesh, LOCT("Draws the NavMesh walkable surface"));
    debugToggle("AI Sensors",        &scene::DebugViewSettings::showNavSensors, LOCT("Draws the view and hearing range of NavMeshSensor"));
    debugToggle("UI Rects",          &scene::DebugViewSettings::showUIRects, LOCT("Overlays UI element rectangles and pivots"));
    debugToggle("Decal Bounds",      &scene::DebugViewSettings::showDecalBounds, LOCT("Draws the projection range of decals"));
    toggle("Selection Outline", &renderer::SelectionSettings::showOutline, LOCT("Outlines the selected object"));
    if (render.selection.showOutline) {
        Field("Outline Width", render.selection.outlineWidth, &d.selection.outlineWidth, LOCT("Thickness of the selection outline"),
              [&] { return ImGui::SliderFloat("##v", &render.selection.outlineWidth, 0.005f, 0.2f, "%.3f"); });
        Field("Outline Color", render.selection.outlineColor, &d.selection.outlineColor, LOCT("Color of the selection outline"),
              [&] { return ImGui::ColorEdit4("##v", render.selection.outlineColor); });
    }
    static const char* const kViewModes[] = { "Lit", "Unlit", "Wireframe Lit", "Wireframe Unlit" };
    Field("View Mode", render.plan.viewMode, &d.plan.viewMode, LOCT("Switches the display between lighting and wireframe"),
          [&] { return EnumCombo(render.plan.viewMode, kViewModes); });
    Field("Cluster Heatmap", render.clustered.debugHeatmap, &d.clustered.debugHeatmap,
          LOCT("Overlays the number of lights per cluster as color (debug)"),
          [&] { return ImGui::Checkbox("##v", &render.clustered.debugHeatmap); });
    Field("Force All Lights", render.clustered.forceAllLights, &d.clustered.forceAllLights,
          LOCT("Ignores assignment and evaluates all lights"),
          [&] { return ImGui::Checkbox("##v", &render.clustered.forceAllLights); });
    Field("Visualize Cascades", render.shadow.debugVisualizeCascades, &d.shadow.debugVisualizeCascades,
          LOCT("Colors the cascades"),
          [&] { return ImGui::Checkbox("##v", &render.shadow.debugVisualizeCascades); });

    // Script Gizmos / Skeleton / IK などはエディター設定が正本で毎フレーム上書きされるので、置き場所だけ案内する。
    if (!Searching()) {
        widgets::NoteText(LOCT("Scene View only overlays (Script Gizmos, Skeleton, IK, ...): Viewport > Overlays"));
        widgets::NoteText(LOCT("Render Pass Viewer: Debug > Render Pass Viewer"));
    }
}

void ProjectSettingsPanel::DrawPhysics(ProjectSettings& settings)
{
    const PhysicsSettings& d = ProjectDefaults().physics;

    if (BeginGroup("Simulation")) {
        Field("Fixed Rate", settings.physics.hz, &d.hz, LOCT("Fixed physics update rate [Hz]. Higher is more stable but heavier"),
              [&] { return ImGui::DragInt("##v", &settings.physics.hz, 1.0f, 1, 1000, "%d Hz"); });
        Field("Substeps", settings.physics.substeps, &d.substeps, LOCT("Number of further divisions of one fixed update"),
              [&] { return ImGui::DragInt("##v", &settings.physics.substeps, 1.0f, 1, 32); });
        Field("Gravity", settings.physics.gravity, &d.gravity, LOCT("Gravitational acceleration [m/s^2]. Character jumps read this too"),
              [&] { return widgets::DragAxes("##v", settings.physics.gravity, 0.05f, -1000.0f, 1000.0f, "%.2f"); });
    }
    EndGroup();

    if (BeginGroup("Layer Collision Matrix", true, "collision layer matrix 衝突 レイヤー")) {
        DrawCollisionMatrix(settings);
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawCollisionMatrix(ProjectSettings& settings)
{
    if (!Matches("Layer Collision Matrix", "collision layer matrix 衝突")) {
        return;
    }

    // 名前の付いたレイヤーだけ並べる。32 本すべてだと 1024 マスになり、使っている数本を探せない。
    std::vector<int> used;
    for (int i = 0; i < 32; ++i)
        if (i == Layer::Default || !settings.game.layerNames[static_cast<std::size_t>(i)].empty()) {
            used.push_back(i);
        }

    if (used.size() < 2) {
        widgets::NoteText(LOCT("Name at least two layers in Tags & Layers to edit the matrix."));
        return;
    }
    widgets::NoteText(LOCT("Unchecked pairs never collide. Triggers are filtered too."));

    // 対称行列なので上三角だけ出す。全面だと同じ組が 2 回現れ、どちらを触ったのか分からない。
    if (ImGui::BeginTable("##collisionMatrix", static_cast<int>(used.size()) + 1,
                          ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_BordersInner
                          | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("");
        for (int column : used) {
            ImGui::TableSetupColumn(LayerLabel(settings, column).c_str(), ImGuiTableColumnFlags_AngledHeader);
        }
        ImGui::TableAngledHeadersRow();
        ImGui::TableHeadersRow();

        for (std::size_t row = 0; row < used.size(); ++row) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(LayerLabel(settings, used[row]).c_str());
            for (std::size_t column = 0; column < used.size(); ++column) {
                ImGui::TableNextColumn();
                if (column < row) {
                    continue;
                }
                const int a = used[row];
                const int b = used[column];
                bool collide = settings.physics.collisionMatrix.CanCollide(a, b);
                ImGui::PushID(a * 32 + b);
                if (ImGui::Checkbox("##pair", &collide)) {
                    settings.physics.collisionMatrix.Set(a, b, collide);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("%s  x  %s", LayerLabel(settings, a).c_str(), LayerLabel(settings, b).c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
}

std::string ProjectSettingsPanel::LayerLabel(const ProjectSettings& settings, int layer)
{
    const std::string& name = settings.game.layerNames[static_cast<std::size_t>(layer)];
    return std::to_string(layer) + ": " + (name.empty() ? "Default" : name);
}

void ProjectSettingsPanel::DrawInput(EditorContext& ctx)
{
    m_inputPath = InputActionsPath(ctx);

    if (!Searching()) {
        if (ImGui::Button(LOC("Reload from Disk"))) {
            if (input::InputActionMap::LoadFromFile(m_inputPath)) {
                m_inputDirty     = false;
                m_inputSaveState = InputSaveState::Saved;
            } else {
                FBZZ_LOG_WARN("Input: could not read %s; keeping current bindings", m_inputPath.c_str());
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Reloads Input.inputactions. Changes not yet written out are discarded"));
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Reset to Defaults..."))) {
            ImGui::OpenPopup("##resetInput");
        }
        if (ConfirmPopup("##resetInput", LOCT("Replace every binding with the engine defaults?"), LOC("Reset"))) {
            input::InputActionMap::LoadDefaults();
            m_inputDirty = true;
            m_inputIdle  = 0.0f;
        }

        // 待機中は他の操作を誤爆させないよう、何を待っているかを明示する。
        if (input::InputActionMap::IsRebinding()) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s",
                               LOCT("Waiting for input. Press the key or button to assign (Esc to cancel)."));
            ImGui::SameLine();
            if (ImGui::SmallButton(LOC("Cancel"))) {
                input::InputActionMap::CancelRebind();
            }
        }
    }

    if (BeginGroup("Preview")) {
        // アクション層は Play 中だけ有効。そのままでは «Current» 表示もハイライトも常に 0 で、ここで確かめられない。
        bool live = input::InputActionMap::IsEnabled();
        Field("Live Preview", live, static_cast<const bool*>(nullptr),
              LOCT("Checks binding behavior on this tab without Play. Switches automatically when Play starts and ends"),
              [&] {
                  if (!ImGui::Checkbox("##v", &live)) {
                      return false;
                  }
                  input::InputActionMap::SetEnabled(live);
                  return true;
              });
    }
    EndGroup();

    if (BeginGroup("Connected Gamepads", false, "gamepad pad stick trigger vibration ゲームパッド")) {
        // 実測値を出す。スティックのドリフト量は個体差があり、デッドゾーンは数値だけでは決められない。
        if (Matches("Connected Gamepads", "gamepad pad stick trigger vibration ゲームパッド")) {
            bool anyConnected = false;
            for (int pad = 0; pad < input::Gamepad::MAX_PADS; ++pad) {
                if (!input::Gamepad::IsConnected(pad)) {
                    continue;
                }
                anyConnected = true;
                ImGui::PushID(pad);
                ImGui::Text(LOCT("Pad %d"), pad);
                ImGui::Indent();
                ImGui::Text(LOCT("Left Stick : %+.3f, %+.3f"),
                            input::Gamepad::Axis(input::GamepadAxis::LEFT_STICK_X, pad),
                            input::Gamepad::Axis(input::GamepadAxis::LEFT_STICK_Y, pad));
                ImGui::Text(LOCT("Right Stick: %+.3f, %+.3f"),
                            input::Gamepad::Axis(input::GamepadAxis::RIGHT_STICK_X, pad),
                            input::Gamepad::Axis(input::GamepadAxis::RIGHT_STICK_Y, pad));
                ImGui::Text(LOCT("Triggers   : L %.3f  R %.3f"),
                            input::Gamepad::Axis(input::GamepadAxis::LEFT_TRIGGER, pad),
                            input::Gamepad::Axis(input::GamepadAxis::RIGHT_TRIGGER, pad));
                std::string pressed;
                for (uint16_t i = 0; i < static_cast<uint16_t>(input::GamepadButton::COUNT); ++i) {
                    const auto button = static_cast<input::GamepadButton>(i);
                    if (!input::Gamepad::ButtonHeld(button, pad)) {
                        continue;
                    }
                    if (!pressed.empty()) {
                        pressed += ", ";
                    }
                    pressed += input::ToString(button);
                }
                ImGui::Text(LOCT("Buttons    : %s"), pressed.empty() ? "-" : pressed.c_str());
                if (ImGui::SmallButton(LOC("Test Vibration"))) {
                    input::Gamepad::SetVibration(0.5f, 0.5f, 0.3f, pad);
                }
                ImGui::Unindent();
                ImGui::PopID();
            }
            if (!anyConnected) {
                widgets::NoteText(LOCT("No gamepads are connected."));
            }
        }
    }
    EndGroup();

    bool dirty = false;
    DrawInputAxes(dirty);
    DrawInputActions(dirty);
    if (dirty) {
        m_inputDirty = true;
        m_inputIdle  = 0.0f;
    }
}

void ProjectSettingsPanel::DrawInputAxes(bool& dirty)
{
    std::vector<std::string> names;
    for (const input::InputAxis& axis : input::InputActionMap::GetAxes()) {
        names.push_back(axis.name);
    }
    const std::string keywords = JoinNames(names) + "axis dead zone sensitivity 軸";

    if (BeginGroup("Axes", true, keywords.c_str())) {
        static const input::InputAxis kAxisDefaults{};
        std::string axisToRemove;

        for (const std::string& name : names) {
            input::InputAxis* axis = input::InputActionMap::FindAxis(name);
            if (!axis) {
                continue;
            }
            const bool groupMatched = m_groupMatched;
            if (!Matches(name.c_str())) {
                continue;
            }
            // 軸名で当たったなら中の行も全部出す。
            m_groupMatched = true;

            ImGui::PushID(name.c_str());
            if (Searching()) {
                ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            }
            if (ImGui::TreeNode(name.c_str())) {
                dirty |= Field("Dead Zone", axis->deadZone, &kAxisDefaults.deadZone,
                               LOCT("Treats inputs smaller than this value as 0. A measure against stick drift"),
                               [&] { return ImGui::SliderFloat("##v", &axis->deadZone, 0.0f, 0.9f, "%.2f"); });
                dirty |= Field("Gravity", axis->gravity, &kAxisDefaults.gravity,
                               LOCT("Speed of returning to 0 when a key is released [1/s]"),
                               [&] { return ImGui::DragFloat("##v", &axis->gravity, 0.1f, 0.0f, 100.0f, "%.1f"); });
                dirty |= Field("Sensitivity", axis->sensitivity, &kAxisDefaults.sensitivity,
                               LOCT("Speed toward the target value when a key is pressed [1/s]"),
                               [&] { return ImGui::DragFloat("##v", &axis->sensitivity, 0.1f, 0.0f, 100.0f, "%.1f"); });
                dirty |= Field("Snap", axis->snap, &kAxisDefaults.snap,
                               LOCT("When reversing direction, starts from 0 once"),
                               [&] { return ImGui::Checkbox("##v", &axis->snap); });
                dirty |= Field("Raw", axis->raw, &kAxisDefaults.raw,
                               LOCT("Does not apply dead zone and smoothing. Use for inputs that are already relative amounts, like mouse movement"),
                               [&] { return ImGui::Checkbox("##v", &axis->raw); });

                char current[32];
                std::snprintf(current, sizeof(current), "%+.3f", input::InputActionMap::GetAxis(name));
                InfoRow("Current Value", current);

                ImGui::Spacing();
                DrawBindingList(LOCT("Positive (+1 while held)"), axis->positive, [&](int i) { input::InputActionMap::BeginRebindAxis(name, 0, i); }, [&](int i) { return input::InputActionMap::IsRebindTarget(name, 0, i); }, dirty);
                DrawBindingList(LOCT("Negative (-1 while held)"), axis->negative, [&](int i) { input::InputActionMap::BeginRebindAxis(name, 1, i); }, [&](int i) { return input::InputActionMap::IsRebindTarget(name, 1, i); }, dirty);
                DrawBindingList(LOCT("Analog (stick / mouse axis)"), axis->analog, [&](int i) { input::InputActionMap::BeginRebindAxis(name, 2, i); }, [&](int i) { return input::InputActionMap::IsRebindTarget(name, 2, i); }, dirty);

                ImGui::Spacing();
                if (ImGui::SmallButton(LOC("Remove Axis"))) {
                    axisToRemove = name;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
            m_groupMatched = groupMatched;
        }

        if (!axisToRemove.empty()) {
            input::InputActionMap::RemoveAxis(axisToRemove);
            dirty = true;
        }

        if (!Searching()) {
            if (DrawNewNameInput("##newaxis", LOCT("New axis name"), LOC("Add Axis"), m_newAxis, sizeof(m_newAxis))) {
                input::InputAxis axis{};
                axis.name = m_newAxis;
                if (input::InputActionMap::AddAxis(axis)) {
                    m_newAxis[0] = '\0';
                    dirty = true;
                }
            }
        }
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawInputActions(bool& dirty)
{
    std::vector<std::string> names;
    for (const input::InputAction& action : input::InputActionMap::GetActions()) {
        names.push_back(action.name);
    }
    const std::string keywords = JoinNames(names) + "action binding アクション";

    if (BeginGroup("Actions", true, keywords.c_str())) {
        std::string actionToRemove;
        for (const std::string& name : names) {
            input::InputAction* action = input::InputActionMap::FindAction(name);
            if (!action) {
                continue;
            }
            if (!Matches(name.c_str())) {
                continue;
            }

            ImGui::PushID(name.c_str());
            // 押下中のアクションは名前を光らせる。動作確認が Play を挟まずにできる。
            const bool held = input::InputActionMap::GetAction(name);
            if (held) {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Success));
            }
            if (Searching()) {
                ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            }
            const bool open = ImGui::TreeNode(name.c_str());
            if (held) {
                ImGui::PopStyleColor();
            }

            if (open) {
                DrawBindingList(LOCT("Bindings"), action->bindings, [&](int i) { input::InputActionMap::BeginRebindAction(name, i); }, [&](int i) { return input::InputActionMap::IsRebindTarget(name, -1, i); }, dirty);
                ImGui::Spacing();
                if (ImGui::SmallButton(LOC("Remove Action"))) {
                    actionToRemove = name;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }

        if (!actionToRemove.empty()) {
            input::InputActionMap::RemoveAction(actionToRemove);
            dirty = true;
        }

        if (!Searching()) {
            if (DrawNewNameInput("##newaction", LOCT("New action name"), LOC("Add Action"), m_newAction, sizeof(m_newAction))) {
                input::InputAction action{};
                action.name = m_newAction;
                if (input::InputActionMap::AddAction(action)) {
                    m_newAction[0] = '\0';
                    dirty = true;
                }
            }
        }
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawAudio(ProjectSettings& settings)
{
    const AudioSettings& d = ProjectDefaults().audio;
    bool dirty = false;

    if (BeginGroup("Output")) {
        dirty |= Field("Master Volume", settings.audio.masterVolume, &d.masterVolume, LOCT("Overall volume"),
                       [&] { return ImGui::SliderFloat("##v", &settings.audio.masterVolume, 0.0f, 1.0f, "%.2f"); });
        dirty |= Field("Voice Limit", settings.audio.voiceLimit, &d.voiceLimit,
                       LOCT("Upper limit of simultaneous voices. When exceeded, sounds with lower AudioSource Priority are folded first (looping sounds are not folded)"),
                       [&] { return ImGui::SliderInt("##v", &settings.audio.voiceLimit, 8, 128); });
        if (auto* audioManager = core::Application::Get().GetAudioManager()) {
            char voices[32];
            std::snprintf(voices, sizeof(voices), "%zu", audioManager->ActiveVoiceCount());
            InfoRow("Active Voices", voices);
        }
    }
    EndGroup();

    auto& buses = settings.audio.buses;
    if (buses.empty()) {
        buses = audio::DefaultBusLayout();
        dirty = true;
    }

    std::vector<std::string> busNames;
    for (const audio::BusDesc& bus : buses) {
        busNames.push_back(bus.name);
    }
    const std::string busKeywords = JoinNames(busNames) + "bus mixer reverb low-pass バス ミキサー 残響";

    if (BeginGroup("Mixer Buses", true, busKeywords.c_str()) && Matches("Mixer Buses", busKeywords.c_str())) {
        widgets::NoteText(LOCT("AudioSource Bus Name and audio.SetBusVolume() refer to these names."));

        int removeIndex = -1;
        if (ImGui::BeginTable("##buses", 6, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg
                                           | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(LOCT("Name"),     ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableSetupColumn(LOCT("Parent"),   ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn(LOCT("Volume"),   ImGuiTableColumnFlags_WidthStretch, 1.3f);
            ImGui::TableSetupColumn(LOCT("Low-pass"), ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn(LOCT("Reverb"),   ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableSetupColumn("",               ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();

            for (std::size_t i = 0; i < buses.size(); ++i) {
                audio::BusDesc& bus = buses[i];
                const bool isMaster = bus.name == audio::kMasterBusName;
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::BeginDisabled(isMaster);
                dirty |= widgets::InputString("##name", bus.name, 64);
                ImGui::EndDisabled();

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (isMaster) {
                    ImGui::TextDisabled("%s", LOCT("(output)"));
                } else {
                    dirty |= widgets::InputString("##parent", bus.parent, 64);
                }

                // Master の音量は上の Master Volume が正本。ここでは触らせない。
                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (isMaster) {
                    float shown = settings.audio.masterVolume;
                    ImGui::BeginDisabled();
                    ImGui::SliderFloat("##volume", &shown, 0.0f, 1.0f, "%.2f");
                    ImGui::EndDisabled();
                } else {
                    dirty |= ImGui::SliderFloat("##volume", &bus.volume, 0.0f, 1.0f, "%.2f");
                }

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-FLT_MIN);
                dirty |= ImGui::SliderFloat("##lowpass", &bus.lowPassCutoff, 0.0f, 1.0f, "%.2f");

                ImGui::TableNextColumn();
                dirty |= ImGui::Checkbox("##reverb", &bus.reverb);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip(LOCT("Receives the reverb of AudioReverbZone. Switching briefly stops sounds that are playing"));
                }

                ImGui::TableNextColumn();
                if (!isMaster && ImGui::SmallButton("x")) {
                    removeIndex = static_cast<int>(i);
                }
                if (!isMaster && ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", LOCT("Remove bus"));
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        if (removeIndex >= 0) {
            buses.erase(buses.begin() + removeIndex);
            dirty = true;
            MarkStructuralEdit();
        }
        if (!Searching() && ImGui::SmallButton(LOC("+ Add Bus"))) {
            audio::BusDesc desc;
            desc.name   = "Bus " + std::to_string(buses.size());
            desc.parent = audio::kMasterBusName;
            buses.push_back(std::move(desc));
            dirty = true;
            MarkStructuralEdit();
        }
    }
    EndGroup();

    // 音量は耳で合わせる作業なので即座に送る。ただしバス構成の組み直しは再生中の音を止めるので、
                    // 名前・親・残響が変わったときだけ組み直す。
    if (!dirty) {
        return;
    }
    auto* audioManager = core::Application::Get().GetAudioManager();
    if (!audioManager) {
        return;
    }
    audioManager->SetVoiceLimit(static_cast<std::size_t>(settings.audio.voiceLimit));
    const std::vector<audio::BusDesc> layout = settings.audio.BuildBusLayout();
    const bool sameGraph =
        layout.size() == audioManager->BusLayout().size() &&
        std::equal(layout.begin(), layout.end(), audioManager->BusLayout().begin(),
                   [](const audio::BusDesc& a, const audio::BusDesc& b) {
                       // 残響 DSP は submix の生成時にしか差し込めないので、reverb も組み直しの条件に入れる。
                       return a.name == b.name && a.parent == b.parent && a.reverb == b.reverb;
                   });
    if (sameGraph) {
        for (const audio::BusDesc& desc : layout) {
            audioManager->SetBusVolume(desc.name, desc.volume);
            audioManager->SetBusLowPass(desc.name, desc.lowPassCutoff);
        }
    } else {
        audioManager->ApplyBusLayout(layout);
    }
}

void ProjectSettingsPanel::DrawTagsAndLayers(ProjectSettings& settings)
{
    // 同居させるのは、どちらも GameObject を分類する ID 表で、新しい敵種別を足すときに両方触るから。
    const std::string tagKeywords = JoinNames(settings.game.tags) + "tag タグ";
    if (BeginGroup("Tags", true, tagKeywords.c_str()) && Matches("Tag List", tagKeywords.c_str())) {
        DrawTags(settings);
    }
    EndGroup();

    std::vector<std::string> layerNames(settings.game.layerNames.begin(), settings.game.layerNames.end());
    const std::string layerKeywords = JoinNames(layerNames) + "layer レイヤー";
    if (BeginGroup("Layers", true, layerKeywords.c_str()) && Matches("Layer List", layerKeywords.c_str())) {
        DrawLayers(settings);
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawTags(ProjectSettings& settings)
{
    auto& tags = settings.game.tags;
    const auto isDuplicate = [&tags](const std::string& tag) {
        return std::count(tags.begin(), tags.end(), tag) > 1;
    };

    int removeIndex = -1;
    if (ImGui::BeginTable("##tags", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##name",   ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##action", ImGuiTableColumnFlags_WidthFixed);
        for (int i = 0; i < static_cast<int>(tags.size()); ++i) {
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            // Untagged は «タグ無し» の意味を持つ予約名なので改名も削除もさせない。
            const bool reserved = tags[static_cast<std::size_t>(i)] == "Untagged";
            const bool duplicate = isDuplicate(tags[static_cast<std::size_t>(i)]);
            if (duplicate) {
                ImVec4 warn = EditorTheme::Color(ThemeColor::Danger);
                warn.w = 0.35f;
                ImGui::PushStyleColor(ImGuiCol_FrameBg, warn);
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            ImGui::BeginDisabled(reserved);
            widgets::InputString("##tag", tags[static_cast<std::size_t>(i)], 64);
            ImGui::EndDisabled();
            if (duplicate) {
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", LOCT("Another tag has the same name."));
                }
            }
            ImGui::TableNextColumn();
            if (!reserved && ImGui::SmallButton(LOC("Remove"))) {
                removeIndex = i;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeIndex >= 0) {
        tags.erase(tags.begin() + removeIndex);
        MarkStructuralEdit();
    }

    if (Searching()) {
        return;
    }

    const std::string newTag = m_newTag;
    const bool exists = std::find(tags.begin(), tags.end(), newTag) != tags.end();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    const bool submit = ImGui::InputTextWithHint("##newtag", LOCT("New tag name"), m_newTag, sizeof(m_newTag),
                                                 ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(newTag.empty() || exists);
    if ((ImGui::SmallButton(LOC("Add Tag")) || submit) && !newTag.empty() && !exists) {
        tags.push_back(newTag);
        m_newTag[0] = '\0';
        MarkStructuralEdit();
    }
    ImGui::EndDisabled();
    if (exists && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s", LOCT("A tag with this name already exists."));
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Reset to Unity Preset..."))) {
        ImGui::OpenPopup("##resetTags");
    }
    if (ConfirmPopup("##resetTags", LOCT("Replace all tags with the Unity preset? Custom tags are removed."), LOC("Reset"))) {
        tags = ProjectDefaults().game.tags;
        MarkStructuralEdit();
    }
}

void ProjectSettingsPanel::DrawLayers(ProjectSettings& settings)
{
    if (ImGui::BeginTable("##layers", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("##index", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("##name",  ImGuiTableColumnFlags_WidthStretch);
        for (int i = 0; i < 32; ++i) {
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%2d", i);
            ImGui::TableNextColumn();
            char hint[32];
            std::snprintf(hint, sizeof(hint), LOCT("User Layer %d"), i);
            char buffer[64];
            std::snprintf(buffer, sizeof(buffer), "%s", settings.game.layerNames[static_cast<std::size_t>(i)].c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputTextWithHint("##layer", hint, buffer, sizeof(buffer))) {
                settings.game.layerNames[static_cast<std::size_t>(i)] = buffer;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    if (Searching()) {
        return;
    }
    ImGui::PushID("layers");
    const bool resetRequested = ImGui::SmallButton(LOC("Reset to Unity Preset..."));
    ImGui::PopID();
    if (resetRequested) {
        ImGui::OpenPopup("##resetLayers");
    }
    if (ConfirmPopup("##resetLayers", LOCT("Replace all layer names with the Unity preset? Scenes keep their layer numbers."), LOC("Reset"))) {
        settings.game.layerNames = {
            "Default", "TransparentFX", "Ignore Raycast", "", "Water", "UI",
            "", "", "", "", "", "", "", "", "", "",
            "", "", "", "", "", "", "", "", "", "",
            "", "", "", "", "", ""
        };
        MarkStructuralEdit();
    }
}

void ProjectSettingsPanel::DrawImport(EditorContext& ctx)
{
    static const FbxImportOptions kDefaults{};
    auto& opt = ctx.defaultImportOptions;

    if (BeginGroup("FBX Defaults")) {
        static const char* const kSourceDcc[]   = { "Auto Detect", "Maya / FBX SDK", "Blender" };
        static const char* const kUpAxis[]      = { "Auto", "Y Up", "Z Up" };
        static const char* const kConvention[]  = { "DirectX (keep G)", "OpenGL (flip G)" };
        static const char* const kCompression[] = { "Auto", "BC1", "BC3", "BC4", "BC5", "BC6H", "BC7", "None" };

        Field("Source DCC", opt.sourceDcc, &kDefaults.sourceDcc, LOCT("Tool exported from. Changes how axes and units are interpreted"),
              [&] { return EnumCombo(opt.sourceDcc, kSourceDcc); });
        Field("Source Up Axis", opt.upAxis, &kDefaults.upAxis, LOCT("Up direction of the export source. Auto follows the file's record"),
              [&] { return EnumCombo(opt.upAxis, kUpAxis); });
        Field("Unit Scale", opt.unitScaleMultiplier, &kDefaults.unitScaleMultiplier, LOCT("Multiplier applied on load"),
              [&] { return ImGui::DragFloat("##v", &opt.unitScaleMultiplier, 0.01f, 0.001f, 100.0f, "%.3fx"); });
        Field("Generate Normals", opt.generateNormals, &kDefaults.generateNormals, LOCT("Generates normals for meshes without them"),
              [&] { return ImGui::Checkbox("##v", &opt.generateNormals); });
        Field("Generate Tangents", opt.generateTangents, &kDefaults.generateTangents, LOCT("Generates tangents for normal maps"),
              [&] { return ImGui::Checkbox("##v", &opt.generateTangents); });
        Field("Normal Map Convention", opt.normalMapConvention, &kDefaults.normalMapConvention,
              LOCT("Direction of the normal map's green channel. If OpenGL format, it is flipped on import"),
              [&] { return EnumCombo(opt.normalMapConvention, kConvention); });
        Field("Texture Sidecars", opt.generateTexDescriptors, &kDefaults.generateTexDescriptors,
              LOCT("Automatically creates .meta for referenced textures"),
              [&] { return ImGui::Checkbox("##v", &opt.generateTexDescriptors); });
        Field("Default Compression", opt.defaultCompression, &kDefaults.defaultCompression,
              LOCT("Default compression format of textures. Auto chooses by use (color, normal, mask)"),
              [&] { return EnumCombo(opt.defaultCompression, kCompression); });
    }
    EndGroup();

    if (BeginGroup("Import Presets", true, "preset プリセット") && Matches("Import Presets", "preset プリセット")) {
        const std::string presetsDir = ImportPresetsDir(ctx);
        if (!m_importPresetsLoaded) {
            m_importPresets = LoadImportPresets(presetsDir);
            m_importPresetsLoaded  = true;
        }
        if (ImGui::SmallButton(LOC("Refresh"))) {
            m_importPresetsLoaded = false;
        }

        if (m_importPresets.empty()) {
            widgets::NoteText(LOCT("No presets in Assets/.import_presets/."));
            widgets::NoteText(LOCT("Create one from the Import Settings dialog (right-click an FBX > Import with Settings...)."));
        } else if (ImGui::BeginTable("##presets", 3, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg
                                                   | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(LOCT("Name"),     ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn(LOCT("Settings"), ImGuiTableColumnFlags_WidthStretch, 2.0f);
            ImGui::TableSetupColumn("",               ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();

            int deleteIndex = -1;
            for (int i = 0; i < static_cast<int>(m_importPresets.size()); ++i) {
                const ImportPresetEntry& p = m_importPresets[static_cast<std::size_t>(i)];
                ImGui::PushID(i);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(p.name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s / %s / x%.2f / %s",
                    p.options.sourceDcc == FbxSourceDcc::Blender ? "Blender" :
                    p.options.sourceDcc == FbxSourceDcc::Maya ? "Maya" : LOCT("Auto"),
                    p.options.upAxis == FbxUpAxis::ZUp ? LOCT("Z Up") :
                    p.options.upAxis == FbxUpAxis::YUp ? LOCT("Y Up") : LOCT("Auto"),
                    p.options.unitScaleMultiplier,
                    p.options.normalMapConvention == NormalMapConvention::OpenGL ? "OpenGL" : "DirectX");
                ImGui::TableNextColumn();
                if (ImGui::SmallButton(LOC("Use as Default"))) {
                    opt = p.options;
                    MarkStructuralEdit();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", LOCT("Copy this preset into FBX Defaults above."));
                }
                ImGui::SameLine();
                if (ImGui::SmallButton(LOC("Delete..."))) {
                    ImGui::OpenPopup("##deletePreset");
                }
                if (ConfirmPopup("##deletePreset", LOCT("Delete this preset file? This cannot be undone."), LOC("Delete"))) {
                    deleteIndex = i;
                }
                ImGui::PopID();
            }
            ImGui::EndTable();

            if (deleteIndex >= 0) {
                const std::string path = m_importPresets[static_cast<std::size_t>(deleteIndex)].path;
                std::error_code ec;
                if (std::filesystem::remove(util::path_util::FromUtf8(path), ec)) {
                    FBZZ_LOG_INFO("Deleted import preset: %s", path.c_str());
                    m_importPresets.erase(m_importPresets.begin() + deleteIndex);
                } else {
                    FBZZ_LOG_ERROR("Failed to delete preset: %s", path.c_str());
                }
            }
        }
    }
    EndGroup();

    if (BeginGroup("Exclude Patterns", false, "exclude suffix backup 除外") && Matches("Exclude Patterns", "exclude suffix backup 除外")) {
        widgets::NoteText(LOCT("Files whose name ends with these suffixes are skipped (built in):"));
        static constexpr const char* kExcluded[] = { "_backup", "_old", "_wip", "_ref", "_tmp", "_test", "_unused", "_bak" };
        std::string joined;
        for (const char* suffix : kExcluded) {
            if (!joined.empty()) {
                joined += "  ";
            }
            joined += suffix;
        }
        ImGui::TextUnformatted(joined.c_str());
    }
    EndGroup();
}

void ProjectSettingsPanel::DrawEditorPreferences(EditorContext& ctx)
{
    const EditorSettings& d = EditorDefaults();

    if (BeginGroup("Language", true, "english japanese 日本語 英語 表示")) {
        loc::Language language = loc::GetLanguage();
        static constexpr loc::Language kDefaultLanguage = loc::Language::English;
        const bool changed = Field("Display Language", language, &kDefaultLanguage,
            LOCT("Display language of the Editor UI. Switches immediately when chosen"),
            [&] {
                bool picked = false;
                if (ImGui::BeginCombo("##v", loc::DisplayName(language))) {
                    for (const loc::Language option : loc::kLanguages) {
                        // 候補は常にその言語自身の表記で出す。日本語表示のまま «英語» としか出ないと戻し方が分からない。
                        if (ImGui::Selectable(loc::DisplayName(option), option == language) && option != language) {
                            language = option;
                            picked = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                return picked;
            });
        if (changed) {
            loc::SetLanguage(language);
        }

        // 訳の埋まり具合。無いと «英語のまま» の箇所が訳の欠けか仕組みの不具合か区別できない。
        if (loc::GetLanguage() != loc::Language::English
            && Matches("Translation Coverage", "translation missing untranslated 訳")) {
            char entries[32];
            std::snprintf(entries, sizeof(entries), "%d", loc::TranslationCount());
            InfoRow("Entries", entries);

            const std::vector<std::string>& missing = loc::MissingKeys();
            char missingText[32];
            std::snprintf(missingText, sizeof(missingText), "%zu", missing.size());
            InfoRow("Untranslated (seen this session)", missingText);

            if (!missing.empty() && ImGui::TreeNode(LOC("Untranslated strings"))) {
                widgets::NoteText(LOCT("Open the panels you want translated, then add these to Localization_ja.inl."));
                if (ImGui::SmallButton(LOC("Copy to Clipboard"))) {
                    std::string text;
                    for (const std::string& key : missing) {
                        text += "{ \"" + key + "\", \"\" },\n";
                    }
                    ImGui::SetClipboardText(text.c_str());
                }
                if (ImGui::BeginChild("##missing", { 0.0f, ImGui::GetTextLineHeightWithSpacing() * 12.0f }, true)) {
                    for (const std::string& key : missing) {
                        ImGui::TextUnformatted(key.c_str());
                    }
                }
                ImGui::EndChild();
                ImGui::TreePop();
            }
        }
    }
    EndGroup();

    if (BeginGroup("Scene Auto Save", true, "autosave backup crash recovery オートセーブ 自動保存 復旧")) {
        Field("Enabled", ctx.sceneAutoSaveEnabled, &d.autosave.enabled,
              LOCT("When there are unsaved changes, saves to Library/AutoSave at fixed intervals. Does not overwrite the main scene file"),
              [&] { return ImGui::Checkbox("##v", &ctx.sceneAutoSaveEnabled); });
        int minutes = (std::max)(1, ctx.sceneAutoSaveIntervalSec / 60);
        const int defaultMinutes = (std::max)(1, d.autosave.intervalSec / 60);
        if (Field("Interval", minutes, &defaultMinutes,
                  LOCT("Saves when this time passes after a change. A notification appears in the last 10 seconds, and it can be postponed"),
                  [&] { return ImGui::SliderInt("##v", &minutes, 1, 60, "%d min"); })) {
            ctx.sceneAutoSaveIntervalSec = minutes * 60;
        }

        if (ctx.sceneAutoSaveEnabled) {
            char next[48];
            if (ctx.sceneAutoSaveRemainingSec < 0.0f) {
                std::snprintf(next, sizeof(next), "%s", LOCT("Not scheduled (no unsaved changes)"));
            } else
                std::snprintf(next, sizeof(next), "%d:%02d",
                              static_cast<int>(ctx.sceneAutoSaveRemainingSec) / 60,
                              static_cast<int>(ctx.sceneAutoSaveRemainingSec) % 60);
            InfoRow("Next Auto Save", next);
        }
    }
    EndGroup();

    if (BeginGroup("Hot Reload", true, "script shader dll compile sound スクリプト シェーダー 音")) {
        Field("Watch Scripts & Shaders", ctx.hotReloadEnabled, &d.general.hotReloadEnabled,
              LOCT("Watches saves of Assets scripts and shaders, builds automatically, and reloads"),
              [&] { return ImGui::Checkbox("##v", &ctx.hotReloadEnabled); });
        Field("Completion Sound", ctx.hotReloadSound, &d.general.hotReloadSound,
              LOCT("Announces hot reload success and failure with sound. You notice even when not looking at the editor"),
              [&] { return ImGui::Checkbox("##v", &ctx.hotReloadSound); });
    }
    EndGroup();
}

} ///< namespace fbzz::editor
