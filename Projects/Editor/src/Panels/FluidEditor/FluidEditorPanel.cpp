/// @file    FluidEditorPanel.cpp
/// @brief   Fluid Editor パネルの枠 (文書の開閉・ツールバー・焼き・Properties・3 列のレイアウト)
/// @author  Hasegawa Jin
/// @date    2026-09-12
#include <Editor/Panels/FluidEditor/FluidEditorPanel.hpp>

#include "FluidEditorExtras.hpp"
#include "FluidEditorInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Fluid/Bake/FluidBakeService.hpp>
#include <Editor/Fluid/Bake/FluidAssetWriters.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/Fluid/Authoring/FluidRecipeWidgets.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/UI/Widgets/ModalDialog.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Asset/Fluid/Import/FluidRecipeCodec.hpp>
#include <Engine/Fluid/Baking/FluidBakeBudget.hpp>
#include <Engine/Fluid/Baking/FluidVolumeBake.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <string>
#include <utility>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {
namespace {

using fluideditor::ClampF;
using fluideditor::SetStatus;

constexpr float kSplitterThickness = 5.0f;
constexpr ImU32 kErrorColor = IM_COL32(255, 96, 80, 255);
constexpr ImU32 kOkColor = IM_COL32(150, 210, 150, 255);
constexpr ImU32 kWarningColor = IM_COL32(255, 200, 80, 255);
constexpr const char* kQualityNames[] = { "Draft", "Standard", "Final" };
constexpr const char* kQualityTips[] = { "Draft - 2D: grid 48 / 96px, 3D: grid 48 / tile 128px. Default while editing",
                                         "Normal - 2D: grid 96 / 128px, 3D: grid 96 / tile 256px",
                                         "Final - same grid and frame resolution as the bake (heavy)" };

void SameLineIfFits(float width)
{
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right) {
        ImGui::SameLine();
    }
}

void NextToolbarItem(const char* label)
{
    SameLineIfFits(ImGui::CalcTextSize(LOCT(label)).x + ImGui::GetStyle().FramePadding.x * 2.0f);
}

std::string DisplayPath(const EditorContext& ctx, const std::string& path)
{
    std::string shown = util::path_util::NormalizePathSeparators(path);
    const std::string root = util::path_util::NormalizePathSeparators(ctx.projectRoot);
    if (!root.empty() && shown.size() > root.size() + 1 && shown.compare(0, root.size(), root) == 0
        && (shown[root.size()] == '/' || shown[root.size()] == '\\')) {
        shown = shown.substr(root.size() + 1);
    }
    return shown;
}

/// @brief 列の境目をつかんで幅を変える。sign はマウスを右 (下) へ動かしたときに value が増えるなら +1。
void Splitter(const char* id, float& value, float sign, ImVec2 size, bool vertical)
{
    ImGui::InvisibleButton(id, size);
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
    if (hot) {
        ImGui::SetMouseCursor(vertical ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
    }
    if (ImGui::IsItemActive()) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        value += sign * (vertical ? delta.x : delta.y);
    }
    if (hot) {
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                                  ImGui::GetColorU32(ImGuiCol_SeparatorHovered));
    }
}

void CenteredText(const char* text, bool disabled)
{
    const float width = ImGui::CalcTextSize(text).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(0.0f, (ImGui::GetContentRegionAvail().x - width) * 0.5f));
    if (disabled) {
        ImGui::TextDisabled("%s", text);
    } else {
        ImGui::TextUnformatted(text);
    }
}

std::string TrimFileName(std::string name)
{
    const auto notSpace = [](unsigned char c) { return std::isspace(c) == 0; };
    name.erase(name.begin(), std::find_if(name.begin(), name.end(), notSpace));
    name.erase(std::find_if(name.rbegin(), name.rend(), notSpace).base(), name.end());
    constexpr const char* kExtension = ".fluid";
    constexpr std::size_t kExtensionLength = 6;
    if (name.size() > kExtensionLength) {
        std::string tail = name.substr(name.size() - kExtensionLength);
        std::transform(tail.begin(), tail.end(), tail.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (tail == kExtension) {
            name.resize(name.size() - kExtensionLength);
        }
    }
    return name;
}

/// @brief 新しい .fluid を置くフォルダ。Asset Browser の «今いるフォルダ» は外から見えない。
/// @note 選んでいるアセット (フォルダならそれ、ファイルならその親) を使い、Assets の外なら既定の置き場へ戻す。
std::string DefaultNewFolder(const EditorContext& ctx)
{
    const std::string assetsRoot = asset::ProjectAssetsDirTextOrRelative(util::path_util::NormalizePathSeparators(ctx.projectRoot));
    if (!ctx.selectedAssetPath.empty()) {
        std::string folder = util::dir_util::IsDirectory(ctx.selectedAssetPath)
            ? ctx.selectedAssetPath
            : util::path_util::GetDirectory(ctx.selectedAssetPath);
        folder = util::path_util::NormalizePathSeparators(folder, true);
        if (!folder.empty()
            && (util::path_util::SamePathText(folder, assetsRoot)
                || util::path_util::IsChildPathText(folder, assetsRoot))) {
            return folder;
        }
    }
    return assetsRoot + "/VFX/Fluid";
}

}

FluidEditorPanel::FluidEditorPanel()
    : m_state(std::make_unique<fluideditor::State>())
{
}

FluidEditorPanel::~FluidEditorPanel() = default;

void FluidEditorPanel::OnInit(EditorContext& ctx)
{
    m_resources = ctx.resources;
    m_context = &ctx;
}

void FluidEditorPanel::OnShutdown()
{
    // 保存関数は this を掴んでいる。パネルが消えた後にレジストリから呼ばれないよう外しておく。
    if (!m_registeredDirtyPath.empty()) {
        AssetDirtyRegistry::MarkClean(m_registeredDirtyPath);
        m_registeredDirtyPath.clear();
    }
    m_state->preview.Shutdown(m_resources);
    if (m_context != nullptr) {
        fluideditor::ShutdownFluidBakedTab(*m_context);
    }
}

void FluidEditorPanel::OnLoadSettings(const EditorSettings& settings)
{
    // 自動保存の入り切りは Extras 側が持っている。設定との往復はここで通す。
    if (m_context != nullptr) {
        fluideditor::SetFluidAutoSaveEnabled(*m_context, settings.autosave.fluidEditor);
    }
    m_followSelection = settings.fluidEditor.followSelection;
    m_recentFluids = settings.fluidEditor.recent;
    auto& state = *m_state;
    const auto& view = settings.fluidEditor.view;
    state.loop = view.loop;
    state.checkerBackground = view.checkerBackground;
    state.preview.SetCheckerBackground(view.checkerBackground);
    state.showOverlays = view.showOverlays;
    state.compareBaked = view.compareBaked;
    state.showVolumeCenterPlane = view.showVolumeCenterPlane;
    state.viewModeChosen = view.viewModeChosen;
    state.viewMode = static_cast<fluideditor::ViewportMode>(view.viewMode);
    state.volumeCenterPlane = static_cast<fluideditor::VolumeCenterPlane>(view.centerPlane);
    state.gizmoOp = static_cast<fluideditor::GizmoOp>(view.gizmo);
    state.preview.SetQuality(static_cast<FluidPreviewQuality>(view.quality));
    state.zoom = view.zoom;
    state.pan = {view.panX, view.panY};
    state.volumeOrbit = {};
    // 設定の復元後に開く最初の文書へ視点を結び、旧文書のパスで再初期化させない。
    state.volumeOrbit.recipePath.clear();
    state.volumeOrbit.initialized = view.orbitInitialized;
    state.volumeOrbit.yawDegrees = view.yaw;
    state.volumeOrbit.pitchDegrees = view.pitch;
    m_outlinerWidth = view.outlinerWidth;
    m_propertiesWidth = view.propertiesWidth;
    m_timelineHeight = view.timelineHeight;
}

void FluidEditorPanel::OnSaveSettings(EditorSettings& settings) const
{
    if (m_context != nullptr) {
        settings.autosave.fluidEditor = fluideditor::FluidAutoSaveEnabled(*m_context);
    }
    settings.fluidEditor.followSelection = m_followSelection;
    settings.fluidEditor.recent = m_recentFluids;
    const auto& state = *m_state;
    auto& view = settings.fluidEditor.view;
    view.loop = state.loop;
    view.checkerBackground = state.checkerBackground;
    view.showOverlays = state.showOverlays;
    view.compareBaked = state.compareBaked;
    view.showVolumeCenterPlane = state.showVolumeCenterPlane;
    view.viewModeChosen = state.viewModeChosen;
    view.viewMode = static_cast<int>(state.viewMode);
    view.centerPlane = static_cast<int>(state.volumeCenterPlane);
    view.gizmo = static_cast<int>(state.gizmoOp);
    view.quality = static_cast<int>(state.preview.Quality());
    view.zoom = state.zoom;
    view.panX = state.pan.x;
    view.panY = state.pan.y;
    view.orbitInitialized = state.volumeOrbit.initialized;
    view.yaw = state.volumeOrbit.yawDegrees;
    view.pitch = state.volumeOrbit.pitchDegrees;
    view.outlinerWidth = m_outlinerWidth;
    view.propertiesWidth = m_propertiesWidth;
    view.timelineHeight = m_timelineHeight;
}

/// @name 文書の開閉・保存

void FluidEditorPanel::RequestOpen(EditorContext& ctx, const std::string& absPath)
{
    if (absPath.empty()) {
        return;
    }
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    if (document.IsOpen() && util::path_util::SamePathText(document.Path(), absPath)) {
        return;
    }

    if (document.IsOpen() && document.IsDirty()) {
        // コールバックは ModalDialog::OnRender の中で走る。そこから別のモーダルを開くと
// 実行中の std::function ごと状態が差し替わるので、ここでは開き直すだけにする。
        EditorContext* context = &ctx;
        const std::string target = absPath;
        ModalDialog::OpenUnsavedChanges(
            LOCT("Fluid Editor - Unsaved Changes"),
            "\"" + util::path_util::GetFilename(document.Path()) + LOCT("\" has unsaved changes.\n") + util::path_util::GetFilename(target) + LOCT(" will be opened. Save first?"),
            [this, context, target]() {
                if (!SaveDocument(*context)) {
                    return false;
                }
                OpenNow(*context, target);
                return true;
            },
            [this, context, target]() { OpenNow(*context, target); });
        return;
    }
    OpenNow(ctx, absPath);
}

void FluidEditorPanel::OpenNow(EditorContext& ctx, const std::string& absPath)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    if (document.InInteractiveEdit()) {
        document.EndInteractiveEdit(ctx, "Move Fluid Part");
    }
    state.viewDrag = {};
    state.timelineDrag = {};
    state.renameTarget = FluidSelection{};

    std::string error;
    if (!document.Open(absPath, error)) {
        SetStatus(state, LOCT("Cannot open: ") + DisplayPath(ctx, absPath) + " (" + error + ")", true);
        Toast::Error(LOCT("Fluid Editor: cannot open ") + util::path_util::GetFilename(absPath));
        return;
    }
    document.selection = FluidSelection{ FluidSelectionKind::Simulation, -1 };
    state.playhead = 0.0f;
    state.playing = false;
    state.hasSent = false;
    state.selectedKey = -1;
    state.gizmoActive = false;
    // 明示選択した表示は個人設定として保持し、未選択の初回だけレシピのBake Modeに合わせる。
    state.volumeRecipeKey = 0;
    RememberRecent(ctx, absPath);
    SetStatus(state, LOCT("Opened: ") + DisplayPath(ctx, absPath), false);
}

void FluidEditorPanel::RememberRecent(EditorContext& ctx, const std::string& absPath)
{
    if (absPath.empty()) {
        return;
    }
    // 表記の違い (区切り文字) で «同じファイルが 2 本» にならないよう、入れる形を揃えてから持つ。
    const std::string normalized = util::path_util::NormalizePathSeparators(absPath);
    if (!m_recentFluids.empty() && util::path_util::SamePathText(m_recentFluids.front(), normalized)) {
        return;
    }
    ForgetRecent(normalized);
    m_recentFluids.insert(m_recentFluids.begin(), normalized);
    if (m_recentFluids.size() > static_cast<std::size_t>(FluidEditorSettings::kMaxRecent)) {
        m_recentFluids.resize(static_cast<std::size_t>(FluidEditorSettings::kMaxRecent));
    }
    // 次の起動へ持ち越す値なので、終了を待たずに書かせる (落ちても «さっき開いていた» が残る)。
    ctx.requests.Post(request::SaveEditorSettings{});
}

void FluidEditorPanel::ForgetRecent(const std::string& absPath)
{
    const auto same = [&absPath](const std::string& entry) {
        return util::path_util::SamePathText(entry, absPath);
    };
    m_recentFluids.erase(std::remove_if(m_recentFluids.begin(), m_recentFluids.end(), same), m_recentFluids.end());
}

void FluidEditorPanel::FollowAssetSelection(EditorContext& ctx)
{
    m_followBlockedPath.clear();
    if (!m_followSelection || !visible) {
        return;
    }
    // 最小化中に対象が入れ替わると、戻ったときに何が起きたか分からない。
    if (!WasContentRendered()) {
        return;
    }

    const std::string& picked = ctx.selectedAssetPath;
    if (picked.empty() || asset::ClassifyAssetPath(picked) != asset::AssetKind::Fluid) {
        return;
    }
    FluidDocument& document = m_state->document;
    if (document.IsOpen() && util::path_util::SamePathText(document.Path(), picked)) {
        return;
    }

    // dirty なら切り替えない: 素朴に追従すると別ファイルのクリックだけで未保存の変更が
// 確認なしに消える事故になる (EditorContext.hpp の openAnimationGraph の注記と同種)。
// 掴んでいる最中も切らない (ギズモのドラッグが宛先を失う)。
    if (document.IsOpen() && (document.IsDirty() || document.InInteractiveEdit())) {
        m_followBlockedPath = picked;
        return;
    }
    OpenNow(ctx, picked);
}

bool FluidEditorPanel::SaveDocument(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    if (!document.IsOpen()) {
        return false;
    }
    // テンプレートを書き換えるのは «たまたま開いていた» ではなく人が選んだ結果であってほしい。
// 選び直す口は名前を付けて保存のモーダル (上書きもそこにある)。
    if (fluideditor::IsFluidTemplatePath(ctx, document.Path())) {
        BeginSaveAs(ctx);
        SetStatus(state, LOCT("This is a template. Save it under a new name"), false);
        // ステータス行はパネルが描かれないと読めない。終了時の一括保存やダイアログ経由でも
// «保存しなかった» ことだけは必ず届くようにする。
        Toast::Warning(LOCT("Templates are not overwritten: ") + util::path_util::GetFilename(document.Path())
                       + LOCT(" (save under a new name)"));
        return false;
    }
    return WriteDocumentToDisk(ctx);
}

bool FluidEditorPanel::WriteDocumentToDisk(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    if (!document.IsOpen()) {
        return false;
    }
    std::string error;
    if (!document.Save(ctx, error)) {
        SetStatus(state, LOCT("Cannot save: ") + error, true);
        Toast::Error("Fluid Editor: " + error);
        return false;
    }
    AssetDirtyRegistry::MarkClean(document.Path());
    m_registeredDirtyPath.clear();
    SetStatus(state, LOCT("Saved: ") + DisplayPath(ctx, document.Path()), false);
    Toast::Success(LOCT("Saved ") + util::path_util::GetFilename(document.Path()));
    return true;
}

void FluidEditorPanel::BeginSaveAs(EditorContext& ctx)
{
    const std::string assetsRoot = asset::ProjectAssetsDirTextOrRelative(util::path_util::NormalizePathSeparators(ctx.projectRoot));
    std::string folder = DefaultNewFolder(ctx);
    // 既定がテンプレート置き場のままだと、そのまま確定したときに原本がもう 1 本増えるだけになる。
    if (folder.empty() || fluideditor::IsFluidTemplatePath(ctx, folder)) {
        folder = assetsRoot + "/VFX/Fluid";
    }
    fluideditor::OpenFluidSaveAsModal(ctx, m_state->document.Path(), folder);
}

void FluidEditorPanel::FinishSaveAs(EditorContext& ctx, const fluideditor::FluidSaveAsResult& result)
{
    fluideditor::State& state = *m_state;
    if (result.action == fluideditor::FluidSaveAsAction::Overwrite) {
        if (WriteDocumentToDisk(ctx)) {
            SetStatus(state, LOCT("Template overwritten: ") + DisplayPath(ctx, state.document.Path()), false);
        }
        return;
    }
    if (result.path.empty()) {
        return;
    }
    if (!m_registeredDirtyPath.empty()) {
        AssetDirtyRegistry::MarkClean(m_registeredDirtyPath);
        m_registeredDirtyPath.clear();
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});
    // 書いた先へ持ち替える。ここから先はただの .fluid なので、Save も自動保存もそのまま通る。
    OpenNow(ctx, result.path);
    SetStatus(state, LOCT("Saved as: ") + DisplayPath(ctx, result.path), false);
    Toast::Success(LOCT("Saved ") + util::path_util::GetFilename(result.path));
}

void FluidEditorPanel::SyncDirtyRegistry(EditorContext& ctx)
{
    const FluidDocument& document = m_state->document;
    const bool dirty = document.IsOpen() && document.IsDirty();
    const std::string current = dirty ? document.Path() : std::string{};
    if (!m_registeredDirtyPath.empty() && m_registeredDirtyPath != current) {
        AssetDirtyRegistry::MarkClean(m_registeredDirtyPath);
        m_registeredDirtyPath.clear();
    }
    if (dirty && m_registeredDirtyPath.empty()) {
        // 終了時の一括保存ダイアログはこれを見る。載せないと Fluid Editor の編集だけ黙って捨てられる。
        EditorContext* context = &ctx;
        AssetDirtyRegistry::Register(current, DisplayPath(ctx, current), "FLUID",
                                     [this, context]() { return SaveDocument(*context); });
        m_registeredDirtyPath = current;
    }
}

void FluidEditorPanel::BeginNewFromPreset(EditorContext& ctx)
{
    const std::string folder = DefaultNewFolder(ctx);
    const auto preset = static_cast<asset::FluidPreset>(m_newPresetIndex);
    EditorContext* context = &ctx;
    ModalDialog::OpenInput(
        LOCT("New Fluid"), "New Fluid",
        [this, context](const std::string& name) { CreateFromPreset(*context, name); },
        "Preset: " + std::string(asset::FluidPresetName(preset)) + "   Folder: " + DisplayPath(ctx, folder));
}

void FluidEditorPanel::CreateFromPreset(EditorContext& ctx, const std::string& rawName)
{
    fluideditor::State& state = *m_state;
    // ModalDialog の中から呼ばれるので、ここで確認のモーダルは出せない (呼び手が未保存でないことを保証する)。
    if (state.document.IsOpen() && state.document.IsDirty()) {
        SetStatus(state, LOCT("There are unsaved changes. Save before creating a new one"), true);
        return;
    }
    const std::string name = TrimFileName(rawName);
    if (name.empty() || name.find_first_of("\\/:*?\"<>|") != std::string::npos) {
        SetStatus(state, LOCT("The file name contains invalid characters: ") + rawName, true);
        return;
    }
    const std::string folder = DefaultNewFolder(ctx);
    if (!util::dir_util::EnsureDirectory(folder)) {
        SetStatus(state, LOCT("Cannot create the folder: ") + DisplayPath(ctx, folder), true);
        return;
    }
    std::string path = folder + "/" + name + ".fluid";
    int suffix = 1;
    while (util::file_io::Exists(path)) {
        path = folder + "/" + name + " " + std::to_string(suffix++) + ".fluid";
    }

    const auto preset = static_cast<asset::FluidPreset>(m_newPresetIndex);
    if (!asset::SaveFluidRecipe(path, asset::MakeFluidPreset(preset))) {
        SetStatus(state, LOCT("Cannot export: ") + DisplayPath(ctx, path), true);
        return;
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});
    OpenNow(ctx, path);
}

/// @name 焼き

void FluidEditorPanel::StartBake(EditorContext& ctx, const BakeOptions& options)
{
    const bool makeVfx = options.makeVfx;
    const bool draft = options.draft;
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    if (!document.IsOpen() || ctx.fluidBake == nullptr) {
        return;
    }
    // 焼きはディスクの .fluid を読む。手元の変更を焼くには先に書く。
    if (!draft && document.IsDirty() && !SaveDocument(ctx)) {
        return;
    }

    FluidBakeRequest request;
    request.fluidPath = document.Path();
    request.draft = draft;
    if (draft) {
        request.recipeOverride = std::make_shared<fluid::FluidRecipe>(document.Recipe());
    }
    if (makeVfx) {
        const std::filesystem::path fluidFile = util::path_util::FromUtf8(document.Path());
        std::filesystem::path vfxFile = fluidFile;
        vfxFile.replace_extension(".vfx");
        request.vfxPath = util::path_util::ToUtf8(vfxFile);
        request.vfxRootName = util::path_util::ToUtf8(fluidFile.stem());
    }

    FluidJobError error;
    const std::uint32_t id = ctx.fluidBake->EnqueueBake(ctx, request, error);
    if (id == 0) {
        SetStatus(state, LOCT("Cannot start baking: ") + error.message + " (" + error.code + ")", true);
        return;
    }
    m_bakeJob = id;
    m_bakeMakesVfx = makeVfx;
    m_bakeVfxPath = request.vfxPath;
    SetStatus(state, draft ? LOCT("Draft bake in progress (saving to Library)...")
                           : makeVfx ? LOCT("Baking (the .vfx opens when done)...") : LOCT("Baking..."), false);
}

void FluidEditorPanel::PollBakeJob(EditorContext& ctx)
{
    if (m_bakeJob == 0 || ctx.fluidBake == nullptr) {
        return;
    }
    const FluidJobStatus* job = ctx.fluidBake->Find(m_bakeJob);
    if (job == nullptr) {
        m_bakeJob = 0;
        return;
    }
    if (!job->Finished()) {
        return;
    }

    const FluidJobState finished = job->state;
    const std::string message = job->message;
    const std::string materialPath = job->materialPath;
    const std::string draftFluidPath = job->draftFluidPath;
    const std::string vfxPath = job->vfxPath.empty() ? m_bakeVfxPath : job->vfxPath;
    m_bakeJob = 0;

    fluideditor::State& state = *m_state;
    switch (finished) {
    case FluidJobState::Done: {
        if (draftFluidPath.empty()) {
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
        // 焼いた結果 (Flipbook / MV) を Baked タブへ渡し、そのタブを前へ出す。
        fluideditor::SetFluidBakedResult(ctx, draftFluidPath.empty() ? state.document.Path() : draftFluidPath,
                                         state.document.Path());
        m_selectBakedTab = true;
        if (m_bakeMakesVfx && !vfxPath.empty()) {
            // Volume Flipbook Baker の «Preview as VFX» と同じ道 (asset.open → Prefab 編集モード)。
            OpArgs args;
            args.Set("path", vfxPath);
            const OpResult result = InvokeOperator(ctx, "asset.open", args);
            if (result.ok) {
                SetStatus(state, LOCT("Baked and created the .vfx: ") + DisplayPath(ctx, vfxPath), false);
            } else {
                SetStatus(state, LOCT("Baked, but cannot open the .vfx: ") + OperatorFailureReason(result), true);
            }
        } else {
            SetStatus(state, !draftFluidPath.empty() ? std::string(LOCT("Draft bake finished (showing the result in Library)"))
                                                   : materialPath.empty() ? std::string(LOCT("Baked"))
                                                   : LOCT("Baked -> ") + DisplayPath(ctx, materialPath),
                      false);
        }
        Toast::Success(LOCT("Fluid baked: ") + util::path_util::GetFilename(state.document.Path()));
        break;
    }
    case FluidJobState::Failed:
        SetStatus(state, LOCT("Bake failed: ") + message, true);
        Toast::Error(LOCT("Fluid bake failed: ") + message);
        break;
    case FluidJobState::Cancelled:
        SetStatus(state, LOCT("Bake stopped"), false);
        break;
    case FluidJobState::Queued:
    case FluidJobState::Running:
    case FluidJobState::Encoding:
        break;
    }
}

/// @name プレビューと再生

void FluidEditorPanel::SyncPreview()
{
    fluideditor::State& state = *m_state;
    const FluidDocument& document = state.document;
    if (!document.IsOpen()) {
        return;
    }
    if (state.hasSent && document.Revision() == state.sentDocRevision
        && state.visibilityGeneration == state.sentVisibilityGeneration) {
        return;
    }

    fluid::FluidRecipe next = document.PreviewRecipe();
    const float from = state.hasSent ? FluidInvalidationTime(state.sentRecipe, next) : 0.0f;
    // hide / solo は文書の Revision を進めないので、プレビューへ渡す鍵は自前の通番にする。
    state.preview.SetRecipe(next, ++state.previewSerial, from);
    state.sentRecipe = std::move(next);
    state.sentDocRevision = document.Revision();
    state.sentVisibilityGeneration = state.visibilityGeneration;
    state.hasSent = true;
}

void FluidEditorPanel::AdvancePlayback()
{
    fluideditor::State& state = *m_state;
    if (!state.playing) {
        return;
    }
    const float duration = fluideditor::TimelineDuration(state.document.Recipe());
    float next = state.playhead + ImGui::GetIO().DeltaTime;
    if (next >= duration) {
        if (state.loop) {
            next = std::fmod(next, duration);
        } else {
            next = duration;
            state.playing = false;
        }
    }
    // 解けていない先へ進むと同じコマで止まって見える。解けた所で待ち、追いついたら進む。
    const float solved = state.preview.SolvedUntil();
    if (state.preview.IsSolving() && next > solved) {
        next = (std::min)(next, (std::max)(solved, state.playhead));
    }
    state.playhead = next;
}

void FluidEditorPanel::HandleShortcuts(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    if (!state.document.IsOpen()) {
        return;
    }
    if (ImGui::GetIO().WantTextInput || ImGui::IsAnyItemActive()) {
        return;
    }

    // Ctrl+Z / Ctrl+Y は Scope::Global の edit.undo / edit.redo がそのまま効く (文書は同じ
// UndoStack へ積むため、ここで拾うと 2 回戻る。ツールバーの Undo / Redo ボタンも不要。
    if (ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S)) {
        (void)SaveDocument(ctx);
    }
    if (ImGui::Shortcut(ImGuiKey_Space)) {
        state.playing = !state.playing;
    }
    if (ImGui::Shortcut(ImGuiKey_LeftArrow, ImGuiInputFlags_Repeat)) {
        fluideditor::StepFrame(state, -1);
    }
    if (ImGui::Shortcut(ImGuiKey_RightArrow, ImGuiInputFlags_Repeat)) {
        fluideditor::StepFrame(state, 1);
    }
    if (ImGui::Shortcut(ImGuiKey_Home)) {
        state.playhead = 0.0f;
        state.playing = false;
    }
    if (ImGui::Shortcut(ImGuiKey_End)) {
        state.playhead = fluideditor::TimelineDuration(state.document.Recipe());
        state.playing = false;
    }
    if (ImGui::Shortcut(ImGuiKey_Delete)) {
        (void)fluideditor::RemoveSelectedPart(ctx, state);
    }
    if (ImGui::Shortcut(ImGuiKey_K)) {
        (void)fluideditor::InsertMotionKeyAtPlayhead(ctx, state);
    }
    if (ImGui::Shortcut(ImGuiKey_F2) && state.document.selection.IsPart()) {
        fluideditor::BeginRename(state, state.document.selection.kind, state.document.selection.index);
    }
}

/// @name 描画

void FluidEditorPanel::DrawRecentEntries(EditorContext& ctx, std::string& picked)
{
    fluideditor::State& state = *m_state;
    const FluidDocument& document = state.document;

    bool pruneMissing = false;
    bool clearAll = false;

    if (m_recentFluids.empty()) {
        ImGui::TextDisabled(LOCT("(none yet)"));
    }
    for (std::size_t i = 0; i < m_recentFluids.size(); ++i) {
        const std::string& path = m_recentFluids[i];
        // 実体を見るのはメニューを開いている間だけ (閉じていれば 1 回も叩かない)。
        const bool exists = util::file_io::Exists(path);
        const bool current = document.IsOpen() && util::path_util::SamePathText(document.Path(), path);
        std::string label = DisplayPath(ctx, path);
        if (!exists) {
            label += LOCT("   (not found)");
        }
        ImGui::PushID(static_cast<int>(i));
        if (!exists) {
            ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
        }
        if (ImGui::MenuItem(label.c_str(), nullptr, current)) {
            picked = path;
        }
        if (!exists) {
            ImGui::PopStyleColor();
        }
        const std::string tip = exists ? path : LOCT("Moved or deleted: ") + path;
        ImGui::SetItemTooltip("%s", tip.c_str());
        ImGui::PopID();
    }
    if (!m_recentFluids.empty()) {
        ImGui::Separator();
        if (ImGui::MenuItem(LOC("Remove missing entries##fe_recent_prune"))) {
            pruneMissing = true;
        }
        if (ImGui::MenuItem(LOC("Clear history##fe_recent_clear"))) {
            clearAll = true;
        }
    }

    if (pruneMissing) {
        const std::size_t before = m_recentFluids.size();
        const auto missing = [](const std::string& entry) { return !util::file_io::Exists(entry); };
        m_recentFluids.erase(std::remove_if(m_recentFluids.begin(), m_recentFluids.end(), missing),
                             m_recentFluids.end());
        SetStatus(state, LOCT("Removed ") + std::to_string(before - m_recentFluids.size()) + LOCT(" entries from history"), false);
        ctx.requests.Post(request::SaveEditorSettings{});
    }
    if (clearAll) {
        m_recentFluids.clear();
        SetStatus(state, LOCT("History cleared"), false);
        ctx.requests.Post(request::SaveEditorSettings{});
    }
}

void FluidEditorPanel::OpenRecent(EditorContext& ctx, const std::string& picked)
{
    if (picked.empty()) {
        return;
    }
    if (!util::file_io::Exists(picked)) {
        // 押しても何も起きないのが一番困る。理由を出したうえで、次からは並べない。
        ForgetRecent(picked);
        ctx.requests.Post(request::SaveEditorSettings{});
        SetStatus(*m_state, LOCT("Cannot open: ") + DisplayPath(ctx, picked) + LOCT(" (no longer exists; removed from history)"),
                  true);
        Toast::Error(LOCT("Fluid Editor: not found ") + util::path_util::GetFilename(picked));
        return;
    }
    RequestOpen(ctx, picked);
}

void FluidEditorPanel::DrawOpenMenu(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    const bool open = document.IsOpen();

    if (ImGui::Button(LOC("Open \xe2\x96\xbc##fe_open"))) {
        ImGui::OpenPopup("##fe_open_popup");
    }
    ImGui::SetItemTooltip(LOCT("Recent .fluid files (up to %d, newest first), create new from a template, replace the recipe with a preset"),
                          FluidEditorSettings::kMaxRecent);

    // 押した結果はポップアップを閉じてから効かせる。開く経路 (RequestOpen) は確認モーダルを開くことがあり、
// ポップアップを描いている最中にもう 1 枚開くと積み順が崩れる。
    std::string picked;
    bool openGallery = false;
    int appliedPreset = -1;

    if (ImGui::BeginPopup("##fe_open_popup")) {
        ImGui::SeparatorText(LOC("Recent"));
        DrawRecentEntries(ctx, picked);

        ImGui::SeparatorText(LOC("New"));
        if (ImGui::MenuItem(LOC("New...##fe_new"))) {
            openGallery = true;
        }
        ImGui::SetItemTooltip(LOCT("Create and open a new .fluid from the template list"));

        // BeginDisabled でなく enabled 引数を使う: 子メニューの窓を挟む間に無効スタックを跨がせない。
        const bool presetMenu = ImGui::BeginMenu(LOC("Preset...##fe_preset"), open);
        // 畳んでいるときだけ説明を出す: 開いていれば «最後の項目» が子メニューへ移り、一覧そのものが見える。
        if (!presetMenu) {
            ImGui::SetItemTooltip(LOCT("Replace the whole recipe with a preset (undoable)"));
        }
        if (presetMenu) {
            for (int i = 0; i < static_cast<int>(asset::FluidPreset::Count); ++i) {
                ImGui::PushID(i);
                if (ImGui::MenuItem(asset::FluidPresetName(static_cast<asset::FluidPreset>(i)))) {
                    appliedPreset = i;
                }
                ImGui::PopID();
            }
            ImGui::EndMenu();
        }
        ImGui::EndPopup();
    }

    if (openGallery) {
        fluideditor::OpenFluidTemplateGallery(ctx);
    }
    if (appliedPreset >= 0) {
        const auto preset = static_cast<asset::FluidPreset>(appliedPreset);
        if (document.Edit(ctx, "Apply Fluid Preset",
                          [preset](fluid::FluidRecipe& recipe) { recipe = asset::MakeFluidPreset(preset); })) {
            document.selection = FluidSelection{ FluidSelectionKind::Simulation, -1 };
            state.playhead = 0.0f;
            ++state.visibilityGeneration;
        }
    }
    OpenRecent(ctx, picked);
}

void FluidEditorPanel::DrawSettingsMenu(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;

    // 記号を押しボタンのラベルにすると ID が «その字» になる。隣のアイコンボタンと衝突しないよう囲う。
    ImGui::PushID("fe_settings");
    if (ImGui::Button(icons::Or(icons::kSettings, "Settings"))) {
        ImGui::OpenPopup("##fe_settings_popup");
    }
    ImGui::SetItemTooltip(LOCT("Autosave, selection following, preview quality"));

    if (ImGui::BeginPopup("##fe_settings_popup")) {
        ImGui::SeparatorText(LOC("Preview Quality"));
        const int quality = static_cast<int>(state.preview.Quality());
        for (int i = 0; i < 3; ++i) {
            ImGui::PushID(i);
            if (ImGui::RadioButton(LOC(kQualityNames[i]), quality == i)) {
                state.preview.SetQuality(static_cast<FluidPreviewQuality>(i));
            }
            ImGui::SetItemTooltip("%s", LOCT(kQualityTips[i]));
            ImGui::PopID();
        }

        ImGui::SeparatorText(LOC("Behaviour"));
        bool autoSave = fluideditor::FluidAutoSaveEnabled(ctx);
        if (ImGui::Checkbox(LOC("Auto Save##fe_autosave"), &autoSave)) {
            fluideditor::SetFluidAutoSaveEnabled(ctx, autoSave);
        }
        ImGui::SetItemTooltip(LOCT("Automatically save the open .fluid after editing has paused for a while (excluding Assets/Templates)"));
        ImGui::Checkbox(LOC("Follow Selection##fe_follow"), &m_followSelection);
        ImGui::SetItemTooltip(LOCT("Move the edit target when a .fluid is selected in the Asset Browser. Does not move while there are unsaved changes (so nothing is silently discarded)"));
        ImGui::EndPopup();
    }
    ImGui::PopID();

    // 品質だけ外に出す: 開かずに切り分けられないと Draft のまま詰めてしまう。
    ImGui::SameLine();
    ImGui::TextDisabled("%s", LOCT(kQualityNames[static_cast<int>(state.preview.Quality())]));
}

void FluidEditorPanel::DrawEffectTemplates(EditorContext& ctx)
{
    if (ImGui::Button(LOC("Effect Templates..."))) {
        m_effectDirectory = DefaultNewFolder(ctx) + "/NewEffect";
        m_effectError.clear();
        ImGui::OpenPopup("##fe_effect_templates");
    }
    ImGui::SetNextWindowSize({ 540.0f, 0.0f }, ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("##fe_effect_templates", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        constexpr const char* names[] = { "Landing", "Charge Release", "Magic Eruption" };
        constexpr const char* ids[] = { "landing", "charge_release", "magic_eruption" };
        widgets::ItemCombo(LOC("Effect"), &m_effectPreset, names, IM_ARRAYSIZE(names));
        const auto layers = MakeFluidEffectLayers(static_cast<FluidEffectTemplate>(m_effectPreset));
        for (const auto& layer : layers)
            ImGui::Text("%5.2fs  %s  (%s)", layer.startDelay, layer.name.c_str(),
                        layer.recipe.render.shading == fluid::FluidShading::Glow ? LOCT("Glow") : LOCT("Smoke"));
        widgets::TextWrapped(LOCT("Creates a .fluid and .mat for each element, then builds a multi-layer .vfx after the 2D bake."));
        ImGui::SetNextItemWidth(390.0f);
        widgets::InputString("New Folder", m_effectDirectory, 512);
        ImGui::TextDisabled(LOCT("Existing folders are not overwritten."));
        if (!m_effectError.empty()) {
            widgets::TextWrapped("%s", m_effectError.c_str());
        }
        const auto* running = ctx.fluidBake != nullptr ? ctx.fluidBake->Find(m_effectJob) : nullptr;
        ImGui::BeginDisabled(ctx.fluidBake == nullptr || (running != nullptr && !running->Finished()));
        if (ImGui::Button(LOC("Create & Bake"))) {
            OpArgs args;
            args.Set("preset", std::string(ids[m_effectPreset]));
            args.Set("path", m_effectDirectory);
            const auto result = InvokeOperator(ctx, "fluid.effect_template.create", args);
            if (result.ok) {
                if (const auto* id = result.data.Find("jobId")) {
                    m_effectJob = static_cast<std::uint32_t>(id->AsInt());
                }
                ImGui::CloseCurrentPopup();
            } else {
                m_effectError = OperatorFailureReason(result);
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button(LOC("Cancel"))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void FluidEditorPanel::DrawToolbar(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    const bool open = document.IsOpen();

    // 1 行目: 何を開いているか + その都度押すもの。
    // ウィンドウのタイトルは保存済みの配置とフォーカス操作の識別子なので、ファイル名はここへ出す。
    if (open) {
        const std::string name =
            util::path_util::GetFilename(document.Path()) + (document.IsDirty() ? " *" : "");
        widgets::TextWrapped("%s", name.c_str());
        ImGui::SetItemTooltip("%s", DisplayPath(ctx, document.Path()).c_str());
    } else {
        ImGui::TextDisabled("%s", LOCT("(no .fluid open)"));
    }
    if (open && fluideditor::IsFluidTemplatePath(ctx, document.Path())) {
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
        ImGui::TextUnformatted(LOCT("This is a template (not autosaved)"));
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip(LOCT("Save becomes \"Save As\". You can choose to overwrite there"));
    }

    ImGui::BeginDisabled(!open);
    if (ImGui::Button(LOC("Save##fe_save"))) {
        (void)SaveDocument(ctx);
    }
    ImGui::SetItemTooltip("Ctrl+S");
    ImGui::EndDisabled();

    const bool busy = open && ctx.fluidBake != nullptr && ctx.fluidBake->IsBusy(document.Path());
    SameLineIfFits(ImGui::CalcTextSize(LOCT("Bake Mode")).x + ImGui::GetStyle().ItemSpacing.x + 72.0f);
    ImGui::BeginDisabled(!open || busy);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(LOCT("Bake Mode"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(72.0f);
    int bakeMode = open ? static_cast<int>(document.Recipe().bake.mode) : 0;
    if (widgets::ItemCombo("##fe_bake_mode", &bakeMode, "2D\0" "3D\0")) {
        (void)document.Edit(ctx, "Set Fluid Bake Mode", [bakeMode](fluid::FluidRecipe& recipe) {
            recipe.bake.mode = static_cast<fluid::FluidBakeMode>(bakeMode);
        });
    }
    ImGui::SetItemTooltip(LOCT("Choose how this .fluid is baked. Saved to the .fluid at the next Bake"));
    ImGui::EndDisabled();

    const bool volumeBake = open && document.Recipe().bake.mode == fluid::FluidBakeMode::Volume3D;
    NextToolbarItem(volumeBake ? "Bake 3D + .mat" : "Bake 2D + .mat");
    ImGui::BeginDisabled(!open || ctx.fluidBake == nullptr || busy);
    if (ImGui::Button(volumeBake ? LOC("Bake 3D + .mat##fe_bake") : LOC("Bake 2D + .mat##fe_bake"))) {
        StartBake(ctx, {});
    }
    ImGui::SetItemTooltip(LOCT("Create / update the flipbook and the adjacent .mat (saves first if unsaved)"));
    NextToolbarItem(volumeBake ? "Bake 3D & Make VFX" : "Bake 2D & Make VFX");
    if (ImGui::Button(volumeBake ? LOC("Bake 3D & Make VFX##fe_bake_vfx")
                                 : LOC("Bake 2D & Make VFX##fe_bake_vfx"))) {
        StartBake(ctx, {.makeVfx = true});
    }
    ImGui::SetItemTooltip(LOCT("Bake, then create a 1-layer .vfx with the .mat applied next to the .fluid and open it in Prefab edit mode"));
    NextToolbarItem(volumeBake ? "Draft Bake 3D" : "Draft Bake 2D");
    if (ImGui::Button(volumeBake ? LOC("Draft Bake 3D##fe_draft") : LOC("Draft Bake 2D##fe_draft"))) {
        StartBake(ctx, {.draft = true});
    }
    ImGui::SetItemTooltip(LOCT("Try at low resolution with fewer frames. Uses unsaved edits and isolates the result in Library"));
    ImGui::EndDisabled();

    if (open) {
        const fluid::FluidRecipe& recipe = document.Recipe();
        const asset::FluidBakeBudget budget = volumeBake
            ? asset::EstimateVolumeBakeBudget(asset::MakeVolumeBakeSettings(recipe, document.Path()))
            : asset::EstimateFluidBakeBudget(recipe);
        constexpr std::uint64_t mib = 1024ull * 1024ull;
        ImGui::TextDisabled(LOCT("Bake estimate: RAM %llu MiB | GPU %llu MiB | disk %llu MiB | atlas %.1f MP"),
            static_cast<unsigned long long>((budget.cpuBytes + mib - 1) / mib),
            static_cast<unsigned long long>((budget.gpuBytes + mib - 1) / mib),
            static_cast<unsigned long long>((budget.diskBytes + mib - 1) / mib),
            static_cast<double>(budget.atlasPixels) / 1000000.0);
        ImGui::SetItemTooltip(LOCT("At Bake start, checks free RAM / disk space and the Atlas limit. GPU is an estimate."));
    }

    if (m_bakeJob != 0 && ctx.fluidBake != nullptr) {
        if (const FluidJobStatus* job = ctx.fluidBake->Find(m_bakeJob); job != nullptr && !job->Finished()) {
            SameLineIfFits(140.0f);
            ImGui::ProgressBar(job->progress, { 140.0f, 0.0f }, FLUID_JOB_STATE_TABLE.ToDisplayCString(job->state, ""));
            NextToolbarItem("Cancel");
            if (ImGui::SmallButton(LOC("Cancel##fe_bake_cancel"))) {
                (void)ctx.fluidBake->Cancel(m_bakeJob);
            }
            const char* stage = job->stage == 2 ? "Output" : job->stage == 1 ? "Render" : "Simulation";
            ImGui::TextDisabled(LOCT("%s | simulation %.1f s | render %.1f s | output %.1f s | elapsed %.1f s"),
                                stage, job->simulationSeconds, job->renderSeconds, job->outputSeconds,
                                job->elapsedSeconds);
            if (job->remainingSeconds >= 0.0f) {
                ImGui::TextDisabled(LOCT("Remaining ~%.1f s"), job->remainingSeconds);
            } else {
                ImGui::TextDisabled("%s", LOCT("Remaining: estimating..."));
            }
            if (volumeBake && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", LOCT("3D simulation and GPU rendering can overlap; shown times are wall-clock estimates."));
            }
            if (!volumeBake && job->slowestRenderFrame >= 0) {
                const char* phase = job->slowestSimulationFrame < 0 ? "warmup" : "sim";
                ImGui::TextDisabled(LOCT("Slowest 2D: %s frame %d %.3f s | render frame %d %.3f s"),
                    phase, job->slowestSimulationFrame, job->slowestSimulationFrameSeconds,
                    job->slowestRenderFrame, job->slowestRenderFrameSeconds);
            }
            if (volumeBake && job->slowestRenderFrame >= 0)
                ImGui::TextDisabled(LOCT("Slowest 3D frame %d: %.3f s wall clock"),
                    job->slowestRenderFrame, job->slowestRenderFrameSeconds);
        }
    }

    NextToolbarItem("Open...");
    DrawOpenMenu(ctx);
    SameLineIfFits(ImGui::GetFontSize() * 12.0f);
    DrawSettingsMenu(ctx);
    NextToolbarItem("Effect Templates...");
    DrawEffectTemplates(ctx);

    if (ctx.fluidBake != nullptr && m_effectJob != 0) {
        if (const auto* job = ctx.fluidBake->Find(m_effectJob)) {
            if (!job->Finished()) {
                ImGui::ProgressBar(job->progress, { -1.0f, 0.0f }, job->message.c_str());
                if (ImGui::SmallButton(LOC("Cancel Template Bake"))) {
                    (void)ctx.fluidBake->Cancel(m_effectJob);
                }
            } else {
                widgets::TextWrapped("%s", job->message.c_str());
                if (!job->vfxPath.empty() && ImGui::SmallButton(LOC("Open Effect VFX"))) {
                    OpArgs args;
                    args.Set("path", job->vfxPath);
                    RunOperator(ctx, "asset.open", args);
                }
            }
        }
    }

    DrawStatusRow(ctx);
}

void FluidEditorPanel::DrawStatusRow(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    const FluidDocument& document = state.document;
    const bool open = document.IsOpen();

    bool anyDrawn = false;
    const auto divider = [&anyDrawn]() {
        if (anyDrawn) {
            SameLineIfFits(ImGui::GetFontSize() * 20.0f);
        }
        anyDrawn = true;
    };

    // 開いていないと読む値を出さない: コマ番号も解けた所も焼く形も、文書が無いと指す相手が居ない。
    if (open) {
        const fluid::FluidRecipe& recipe = document.Recipe();

        divider();
        const int frames = fluideditor::FluidViewportLiveFrameCount(state, recipe);
        ImGui::Text("%d / %d", fluideditor::FluidViewportLiveFrame(state, recipe, frames) + 1, frames);
        ImGui::SetItemTooltip(LOCT("Current frame / frames to bake. Left / Right step 1 frame, Space plays"));
        ImGui::SameLine();
        ImGui::TextDisabled("%.2f s", state.playhead);

        divider();
        const float duration = fluideditor::TimelineDuration(recipe);
        const float solved = ClampF(state.preview.SolvedUntil(), 0.0f, duration);
        ImGui::TextDisabled("%s", LOCT("solved"));
        ImGui::SameLine();
        ImGui::ProgressBar(duration > 0.0f ? solved / duration : 0.0f,
                           { 90.0f, ImGui::GetTextLineHeight() }, "");
        ImGui::SetItemTooltip(LOCT("Solved contiguously from the start (%.2f s / %.2f s)%s"), solved, duration,
                              state.preview.IsSolving() ? LOCT("\nStill solving in the background") : "");
        ImGui::SameLine();
        ImGui::TextDisabled("%.2f s", solved);

        divider();
        const bool volume = recipe.bake.mode == fluid::FluidBakeMode::Volume3D;
        ImGui::TextDisabled(LOCT("Bake %s"), volume ? "3D" : "2D");
        ImGui::SetItemTooltip(LOCT("The shape this .fluid bakes ([bake] Mode; change it in the Outliner's Bake).\n"
                                   "The viewport's 2D / 3D is only the view; if it differs from the bake shape, the viewport tells you"));
    }

    if (m_autoSaveNotice > 0.0f) {
        divider();
        ImGui::PushStyleColor(ImGuiCol_Text, kOkColor);
        ImGui::TextUnformatted(LOCT("Autosaved"));
        ImGui::PopStyleColor();
    }
    if (!m_followBlockedPath.empty()) {
        divider();
        ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
        ImGui::TextUnformatted(LOCT("Following is paused because of unsaved changes"));
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", DisplayPath(ctx, m_followBlockedPath).c_str());
        ImGui::SameLine();
        // 追従が止まったことは分かっても «行く手段» が無いと結局 Asset Browser へ戻ることになる。
        if (ImGui::SmallButton(LOC("Switch##fe_follow_switch"))) {
            RequestOpen(ctx, m_followBlockedPath);
        }
        ImGui::SetItemTooltip(LOCT("Switch to the selected .fluid (asks whether to save or discard)"));
    }
    // 状態だけは開いていなくても出す: «開けません» «作れません» は文書が無いときにこそ出る。
    if (!state.status.empty()) {
        divider();
        ImGui::PushStyleColor(ImGuiCol_Text, state.statusIsError ? kErrorColor : kOkColor);
        widgets::TextWrapped("%s", loc::RuntimeText(state.status.c_str()));
        ImGui::PopStyleColor();
    }
}

void FluidEditorPanel::DrawConflictBar()
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    ImGui::PushStyleColor(ImGuiCol_Text, kWarningColor);
    ImGui::TextUnformatted(LOCT("This .fluid was rewritten externally (AI / Baker) and conflicts with unsaved changes."));
    ImGui::PopStyleColor();
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Reload##fe_conflict_reload"))) {
        document.ReloadFromDisk();
        fluideditor::ClampSelection(state);
        SetStatus(state, LOCT("Reloaded from disk"), false);
    }
    ImGui::SetItemTooltip(LOCT("Discard local changes and use the disk contents"));
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Keep mine##fe_conflict_keep"))) {
        document.KeepLocal();
        SetStatus(state, LOCT("Kept local changes (the next Save overwrites the disk)"), false);
    }
    ImGui::SetItemTooltip(LOCT("Keep local changes. The next Save overwrites the disk"));
}

void FluidEditorPanel::DrawEmptyState(EditorContext& ctx)
{
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float blockHeight = ImGui::GetTextLineHeightWithSpacing() * 2.0f + ImGui::GetFrameHeightWithSpacing() * 2.0f;
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (std::max)(0.0f, (avail.y - blockHeight) * 0.5f));

    CenteredText(LOCT("Open a .fluid (double-click in Asset Browser)"), false);
    CenteredText("or start from a preset", true);
    ImGui::Spacing();

    const float comboWidth = 180.0f;
    const char* buttonLabel = LOCT("New from preset...");
    const float buttonWidth = ImGui::CalcTextSize(buttonLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    const float total = comboWidth + ImGui::GetStyle().ItemSpacing.x + buttonWidth;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (std::max)(0.0f, (ImGui::GetContentRegionAvail().x - total) * 0.5f));
    ImGui::SetNextItemWidth(comboWidth);
    const auto current = static_cast<asset::FluidPreset>(m_newPresetIndex);
    if (ImGui::BeginCombo("##fe_new_preset", asset::FluidPresetName(current))) {
        for (int i = 0; i < static_cast<int>(asset::FluidPreset::Count); ++i) {
            ImGui::PushID(i);
            if (ImGui::Selectable(asset::FluidPresetName(static_cast<asset::FluidPreset>(i)), i == m_newPresetIndex)) {
                m_newPresetIndex = i;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button(buttonLabel)) {
        BeginNewFromPreset(ctx);
    }
    ImGui::SetItemTooltip(LOCT("Create in: %s"), DisplayPath(ctx, DefaultNewFolder(ctx)).c_str());

    ImGui::Spacing();
    const char* galleryLabel = LOCT("Browse templates...");
    const float galleryWidth = ImGui::CalcTextSize(galleryLabel).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()
                         + (std::max)(0.0f, (ImGui::GetContentRegionAvail().x - galleryWidth) * 0.5f));
    if (ImGui::Button(galleryLabel)) {
        fluideditor::OpenFluidTemplateGallery(ctx);
    }
    ImGui::SetItemTooltip(LOCT("Choose from a list with picture previews"));
}

void FluidEditorPanel::DrawProperties(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;
    fluidui::FluidWidgetContext widgetContext;
    widgetContext.projectRoot = ctx.projectRoot;
    ImGui::PushID(document.Path().c_str());
    ImGui::PushID(static_cast<int>(document.selection.kind));
    ImGui::PushID(document.selection.index);

    // 即時モードの編集はコピーへ書き、毎フレーム Commit へ渡す (ドラッグ中の変更は 1 つの Undo にまとまる)。
    fluid::FluidRecipe working = document.Recipe();
    const float previousBakeStart = working.output.warmup;
    bool changed = false;
    const char* label = "Edit Fluid";
    const FluidSelection selection = document.selection;
    switch (selection.kind) {
    case FluidSelectionKind::Simulation:
        ImGui::SeparatorText(LOC("Simulation"));
        changed = fluidui::EditSimulation(widgetContext, working);
        label = "Edit Fluid Simulation";
        break;
    case FluidSelectionKind::Look:
        ImGui::SeparatorText(LOC("Look"));
        changed = fluidui::EditLook(widgetContext, working);
        label = "Edit Fluid Look";
        break;
    case FluidSelectionKind::Output:
        ImGui::SeparatorText(LOC("Output"));
        changed = fluidui::EditOutput(widgetContext, working);
        ImGui::TextDisabled(LOCT("Playhead: %.2f s (simulation %.2f s)"), state.playhead,
                            working.output.warmup + state.playhead);
        {
            const int frameCount = std::clamp(working.output.columns, 1, 32)
                                 * std::clamp(working.output.rows, 1, 32);
            const float frameDt = (std::max)(working.output.duration, 0.05f) / static_cast<float>(frameCount);
            const int playheadFrame = std::clamp(static_cast<int>(std::lround(state.playhead / frameDt)),
                                                 0, frameCount);
            const float playhead = static_cast<float>(playheadFrame) * frameDt;
            ImGui::BeginDisabled(playhead <= 0.0f || working.output.warmup + playhead > 30.0f);
            if (ImGui::Button(LOC("Start at Playhead"))) {
                working.output.warmup += playhead;
                state.playing = false;
                changed = true;
            }
            ImGui::SetItemTooltip(LOCT("Snap the playhead to a frame and set it as Bake Start. The recorded length is kept"));
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(playhead < 0.05f || playhead >= working.output.duration);
            if (ImGui::Button(LOC("End at Playhead"))) {
                working.output.duration = playhead;
                state.playing = false;
                changed = true;
            }
            ImGui::SetItemTooltip(LOCT("Set the playhead as Bake End"));
            ImGui::EndDisabled();
        }
        label = "Edit Fluid Output";
        break;
    case FluidSelectionKind::Bake:
        ImGui::SeparatorText(LOC("Bake"));
        changed = fluidui::EditBake(widgetContext, working);
        label = "Edit Fluid Bake Settings";
        break;
    case FluidSelectionKind::Source:
    case FluidSelectionKind::Force:
    case FluidSelectionKind::Collider: {
        if (selection.index < 0 || selection.index >= fluidui::PartCount(working, selection.kind)) {
            ImGui::TextDisabled(LOCT("(no part selected)"));
            break;
        }
        const std::string title = fluidui::PartDisplayName(working, selection.kind, selection.index);
        ImGui::SeparatorText(title.c_str());
        ImGui::PushID("fe_part_header");
        if (bool* enabled = fluidui::PartEnabled(working, selection.kind, selection.index)) {
            changed |= ImGui::Checkbox(LOC("Enabled"), enabled);
        }
        ImGui::PopID();
        ImGui::Spacing();
        if (selection.kind == FluidSelectionKind::Source) {
            changed |= fluidui::EditSource(widgetContext, working, selection.index);
            label = "Edit Fluid Source";
        } else if (selection.kind == FluidSelectionKind::Force) {
            changed |= fluidui::EditForce(widgetContext, working, selection.index);
            label = "Edit Fluid Force";
        } else {
            changed |= fluidui::EditCollider(widgetContext, working, selection.index);
            label = "Edit Fluid Collider";
        }
        break;
    }
    case FluidSelectionKind::None:
        ImGui::TextDisabled(LOCT("Select an item in the Outliner to show its settings here"));
        break;
    }
    document.Commit(ctx, label, working, changed);
    if (changed && selection.kind == FluidSelectionKind::Output) {
        const fluid::FluidOutputSettings& output = document.Recipe().output;
        state.playhead = std::clamp(state.playhead + previousBakeStart - output.warmup,
                                    0.0f, fluideditor::TimelineDuration(document.Recipe()));
    }
    ImGui::PopID();
    ImGui::PopID();
    ImGui::PopID();
}

/// @note フレームの流れ

void FluidEditorPanel::OnBeforeBegin(EditorContext& ctx)
{
    m_resources = ctx.resources;
    m_context = &ctx;
    // NoAutoMerge はメイン HWND 内の座標でも専用 HWND を作る。親を持たせずタスクバーにも表示する。
    ImGuiWindowClass windowClass;
    windowClass.ParentViewportId = 0;
    windowClass.ViewportFlagsOverrideSet = ImGuiViewportFlags_NoAutoMerge;
    windowClass.ViewportFlagsOverrideClear = ImGuiViewportFlags_NoDecoration | ImGuiViewportFlags_NoTaskBarIcon;
    ImGui::SetNextWindowClass(&windowClass);

    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    ImVec2 initialSize{ 1280.0f, 760.0f };
    if (mainViewport != nullptr) {
        initialSize.x = (std::min)(initialSize.x, mainViewport->WorkSize.x * 0.9f);
        initialSize.y = (std::min)(initialSize.y, mainViewport->WorkSize.y * 0.9f);
        const ImVec2 center{ mainViewport->WorkPos.x + mainViewport->WorkSize.x * 0.5f,
                             mainViewport->WorkPos.y + mainViewport->WorkSize.y * 0.5f };
        ImGui::SetNextWindowPos(center, ImGuiCond_FirstUseEver, { 0.5f, 0.5f });
    }
    ImGui::SetNextWindowSize(initialSize, ImGuiCond_FirstUseEver);

    if (const auto openRequest = ctx.requests.Take<request::OpenFluidEditor>();
        openRequest && !openRequest->path.empty()) {
        RequestOpen(ctx, openRequest->path);
        // 既に開いている OS ウィンドウも前へ出す (EditorApp は閉じているときだけ開く)。
        ImGui::SetNextWindowFocus();
    }
    FollowAssetSelection(ctx);

    m_autoSaveNotice = (std::max)(m_autoSaveNotice - ImGui::GetIO().DeltaTime, 0.0f);

}

HotkeyScope FluidEditorPanel::GetHotkeyScope() const
{
    // 何も開いていない Fluid Editor はキーの文脈を持たない。
    // ここで名乗ると、フォーカスがあるだけで Ctrl+S がシーンへ届かなくなる。
    if (m_state == nullptr || !m_state->document.IsOpen()) {
        return HotkeyScope::None;
    }
    return HotkeyScope::FluidEditor;
}

void FluidEditorPanel::OnRenderContent(EditorContext& ctx)
{
    fluideditor::State& state = *m_state;
    FluidDocument& document = state.document;

    // フォーカスの申告は IPanel::OnRender が GetHotkeyScope() を見て行う。
    ImGui::PushID("fluid_editor");
    fluideditor::EndStaleDrags(ctx, state);
    HandleShortcuts(ctx);

    DrawToolbar(ctx);
    // テンプレート一覧は文書を開いていなくても出す (何も無い所から作り始める道)。
    if (const std::string created = fluideditor::DrawFluidTemplateGallery(ctx, DefaultNewFolder(ctx));
        !created.empty()) {
        ctx.requests.Post(request::RefreshAssetBrowser{});
        RequestOpen(ctx, created);
    }
    if (const fluideditor::FluidSaveAsResult saveAs = fluideditor::DrawFluidSaveAsModal(ctx, document);
        saveAs.action != fluideditor::FluidSaveAsAction::None) {
        FinishSaveAs(ctx, saveAs);
    }
    if (document.IsOpen() && document.HasExternalConflict()) {
        DrawConflictBar();
    }
    ImGui::Separator();

    if (!document.IsOpen()) {
        DrawEmptyState(ctx);
        ImGui::PopID();
        return;
    }

    fluideditor::ClampSelection(state);
    fluideditor::ClampKeySelection(state);


    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float height = (std::max)(avail.y, 1.0f);
    const bool compact = avail.x < ImGui::GetFontSize() * 58.0f;
    const float fixed = kSplitterThickness * 2.0f + style.ItemSpacing.x * 4.0f;
    if (!compact) {
        m_outlinerWidth = ClampF(m_outlinerWidth, 140.0f, (std::max)(140.0f, avail.x * 0.4f));
        m_propertiesWidth = ClampF(m_propertiesWidth, 220.0f, (std::max)(220.0f, avail.x * 0.5f));
    }
    float centerWidth = avail.x - m_outlinerWidth - m_propertiesWidth - fixed;
    if (!compact && centerWidth < 160.0f) {
        m_propertiesWidth = (std::max)(220.0f, m_propertiesWidth - (160.0f - centerWidth));
        centerWidth = (std::max)(avail.x - m_outlinerWidth - m_propertiesWidth - fixed, 80.0f);
    }

    if (!compact) {
        ImGui::BeginChild("##fe_outliner", { m_outlinerWidth, height }, ImGuiChildFlags_Borders);
        fluideditor::DrawOutliner(ctx, state);
        ImGui::EndChild();
        ImGui::SameLine();
        Splitter("##fe_split_left", m_outlinerWidth, 1.0f, { kSplitterThickness, height }, true);
        ImGui::SameLine();
    }

    const auto drawCenter = [&]() {
        ImGui::BeginChild("##fe_center", { compact ? 0.0f : centerWidth, compact ? 0.0f : height }, ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        {
            const float centerHeight = ImGui::GetContentRegionAvail().y;
            const float timelineMax = (std::max)(32.0f, centerHeight * 0.55f);
            float timelineHeight = ClampF(m_timelineHeight, (std::min)(90.0f, timelineMax), timelineMax);
            const float viewportHeight =
                (std::max)(1.0f, centerHeight - timelineHeight - kSplitterThickness - style.ItemSpacing.y * 2.0f);
            // NoMove が要る: ImGuizmo は ImGui の項目を使わないので掴んでも ActiveId が立たず、
            // «何も無い所のドラッグ» としてウィンドウ移動が始まる。移動の取り消しはマウス下の
            // ウィンドウ (= この子) の NoMove を見るので、ここに付ければ止まる。
            ImGui::BeginChild("##fe_viewport", { 0.0f, viewportHeight }, ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
                                  | ImGuiWindowFlags_NoMove);
            if (ImGui::BeginTabBar("##fe_view_tabs")) {
                if (ImGui::BeginTabItem(LOC("Viewport###fe_tab_view"))) {
                    fluideditor::DrawViewport(ctx, state);
                    ImGui::EndTabItem();
                }
                if (fluideditor::HasFluidBakedResult(ctx)) {
                    const ImGuiTabItemFlags flags = m_selectBakedTab ? ImGuiTabItemFlags_SetSelected : 0;
                    m_selectBakedTab = false;
                    if (ImGui::BeginTabItem(LOC("Baked###fe_tab_baked"), nullptr, flags)) {
                        fluideditor::DrawFluidBakedTab(ctx, state);
                        ImGui::EndTabItem();
                    }
                }
                ImGui::EndTabBar();
            }
            ImGui::EndChild();
            Splitter("##fe_split_timeline", timelineHeight, -1.0f,
                     { (std::max)(ImGui::GetContentRegionAvail().x, 1.0f), kSplitterThickness }, false);
            if (ImGui::IsItemActive()) {
                m_timelineHeight = timelineHeight;
            }
            ImGui::BeginChild("##fe_timeline", { 0.0f, 0.0f }, ImGuiChildFlags_Borders,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            fluideditor::DrawTimeline(ctx, state);
            ImGui::EndChild();
        }
        ImGui::EndChild();
    };

    if (compact) {
        if (ImGui::BeginTabBar("##fe_layout_tabs")) {
            if (ImGui::BeginTabItem(LOC("Preview"))) {
                drawCenter();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(LOC("Outliner"))) {
                ImGui::BeginChild("##fe_outliner", { 0.0f, 0.0f }, ImGuiChildFlags_Borders);
                fluideditor::DrawOutliner(ctx, state);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(LOC("Properties"))) {
                ImGui::BeginChild("##fe_properties", { 0.0f, 0.0f }, ImGuiChildFlags_Borders);
                DrawProperties(ctx);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    } else {
        drawCenter();

        ImGui::SameLine();
        Splitter("##fe_split_right", m_propertiesWidth, -1.0f, { kSplitterThickness, height }, true);
        ImGui::SameLine();
        ImGui::BeginChild("##fe_properties", { 0.0f, height }, ImGuiChildFlags_Borders);
        DrawProperties(ctx);
        ImGui::EndChild();
    }

    widgets::DrawAssetPickerModal(ctx.resources, ctx.imguiRenderer, widgets::AssetPickerHost::FLUID_EDITOR);
    ImGui::PopID();
}

}
