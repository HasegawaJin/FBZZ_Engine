/// @file    PrefabEditSession.cpp
/// @brief   Prefab 編集モード — .prefab を隔離状態で開いて直接編集する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Prefab/PrefabEditSession.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Widgets/ModalDialog.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/Localization.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

std::vector<scene::EntityID> PrefabEditSession::CollectRoots(scene::Scene& scene)
{
    std::vector<scene::EntityID> roots;
    for (auto& go : scene.GameObjects()) {
        if (go.IsRuntimeGenerated()) {
            continue;
        }
        if (go.GetParent() == nullptr) {
            roots.push_back(go.GetID());
        }
    }
    return roots;
}

void PrefabEditSession::Enter(EditorContext& ctx, const std::string& assetRelPath)
{
    if (m_hooks.rejectWhileSceneSaving()) {
        return;
    }
    if (assetRelPath.empty() || !ctx.activeScene) {
        return;
    }

    // Play 中の編集は状態が混ざるので受け付けない。
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        FBZZ_LOG_WARN("Prefab edit: stop play mode first");
        return;
    }
    // 既に編集中なら、いったん保存して閉じてから開き直す。
    if (ctx.InPrefabEditMode()) {
        Exit(ctx, true);
    }

    const std::string diskPath = ToProjectAssetDiskPath(ctx.projectRoot, assetRelPath);
    if (!util::file_io::Exists(diskPath)) {
        FBZZ_LOG_ERROR("Prefab edit: asset not found: %s", diskPath.c_str());
        return;
    }

    // 編集中シーンを退避
    // 保存を強制せず「メモリ上に退避」し、閉じたときに dirty も含め元の状態へ戻す。
    // 非表示を外してから採るのは、隠す前の activeSelf を記録するため —
    // 隠したまま false を焼くと表示へ戻す手立てが無くなる。
    m_hooks.captureViewState();
    m_hooks.removeEditorHiding();
    m_stashedScene     = SceneIO::Serialize(*ctx.activeScene);
    m_hooks.restoreEditorHiding();
    if (m_stashedScene.empty()) {
        FBZZ_LOG_ERROR("Prefab edit: failed to snapshot the current scene");
        return;
    }
    m_stashedScenePath = ctx.currentScenePath;
    m_stashedDirty     = ctx.sceneDirty;
    m_stashedSelection.clear();
    for (const scene::EntityID id : ctx.selectedEntities)
        if (auto* go = ctx.activeScene->GetGameObject(id)) {
            m_stashedSelection.push_back(go->instanceId);
        }

    // プレファブだけの状態にする
    ctx.activeScene->Clear();
    ClearEntitySelection(ctx);
    ctx.lockedEntities.clear();
    ctx.editorHiddenGuids.clear();
    m_hooks.clearUndo();

    std::vector<scene::EntityID> roots;
    if (!PrefabSerializer::Instantiate(*ctx.activeScene, diskPath, roots) || roots.empty()) {
        FBZZ_LOG_ERROR("Prefab edit: failed to open %s", assetRelPath.c_str());
        // 開けなかったので退避したシーンを戻す。
        SceneIO::Deserialize(*ctx.activeScene, m_stashedScene);
        m_stashedScene.clear();
        m_hooks.applyViewState();
        m_hooks.rebuildEditorUi();
        return;
    }

    // 編集面は「プレファブ本体」を触るため prefabAssetPath は消す (残すと自インスタンスに
    // 見え Apply/Revert/Overrides が壊れる)。prefabSourceId は残す — SaveSelection が
    // 保存時に「アセットへ書く id」として使うため、消すと override の対応付けが切れる。
    for (auto& go : ctx.activeScene->GameObjects()) {
        go.prefabAssetPath.clear();
        go.prefabSourceSnapshot.clear();
    }

    ctx.prefabEditPath  = assetRelPath;
    ctx.prefabEditDirty = false;
    m_saved     = false;
    m_diskPath  = diskPath;
    SelectEntity(ctx, roots.front());

    m_hooks.rebuildEditorUi();
    m_hooks.updateWindowTitle();
    FBZZ_LOG_INFO("Editing prefab: %s", assetRelPath.c_str());
}

bool PrefabEditSession::Save(EditorContext& ctx)
{
    if (!ctx.InPrefabEditMode() || !ctx.activeScene) {
        return false;
    }

    const std::vector<scene::EntityID> roots = CollectRoots(*ctx.activeScene);
    if (roots.empty()) {
        FBZZ_LOG_WARN("Prefab edit: nothing to save (no root objects)");
        return false;
    }

    if (!PrefabSerializer::SaveSelection(*ctx.activeScene, roots, m_diskPath)) {
        FBZZ_LOG_ERROR("Prefab edit: save failed: %s", m_diskPath.c_str());
        return false;
    }

    ctx.prefabEditDirty = false;
    m_saved     = true;
    m_hooks.updateWindowTitle();
    return true;
}

void PrefabEditSession::Exit(EditorContext& ctx, bool save)
{
    if (!ctx.InPrefabEditMode() || !ctx.activeScene) {
        return;
    }

    const std::string editedPath = ctx.prefabEditPath;
    if (save) {
        Save(ctx);
    }
    // このセッション中に一度でも保存していれば、アセットは既に変わっている。
    const bool saved = m_saved;

    // 退避していたシーンを戻す
    ctx.activeScene->Clear();
    ClearEntitySelection(ctx);
    m_hooks.clearUndo();

    if (!m_stashedScene.empty() &&
        !SceneIO::Deserialize(*ctx.activeScene, m_stashedScene)) {
        // ここで失敗すると編集中だったシーンを失う。握り潰さず必ず知らせる。
        FBZZ_LOG_ERROR("Prefab edit: failed to restore the previous scene");
    }

    ctx.currentScenePath = m_stashedScenePath;
    ctx.sceneDirty       = m_stashedDirty;
    // 編集に入るとき退避した非表示 / ロックをシーンごと戻す。
    m_hooks.applyViewState();

    // 選択は EntityID ではなく GUID で戻す (再構築で ID が変わるため)。
    {
        std::vector<scene::EntityID> restored;
        for (const std::string& guid : m_stashedSelection)
            if (auto* go = ctx.activeScene->FindByGuid(guid)) {
                restored.push_back(go->GetID());
            }
        SelectEntities(ctx, std::move(restored), SelectionReveal::Skip);
    }

    ctx.prefabEditPath.clear();
    ctx.prefabEditDirty = false;
    m_stashedScene.clear();
    m_stashedSelection.clear();
    m_diskPath.clear();
    m_saved = false;

    // 保存したなら、戻ってきたシーンのインスタンスへ反映する
    // 反映しないと「直したのに変わらない」ことになる。各インスタンスの個別調整は保つ。
    if (saved) {
        const int updated = PrefabSerializer::PropagateToInstances(
            *ctx.activeScene, editedPath, scene::EntityID{}, ctx.projectRoot);
        if (updated > 0) {
            m_hooks.markSceneDirty();
            FBZZ_LOG_INFO("Prefab saved: %s (%d instance(s) updated)",
                          editedPath.c_str(), updated);
        }
        ctx.requests.Post(request::RefreshAssetBrowser{});
    }

    m_hooks.rebuildEditorUi();
    m_hooks.updateWindowTitle();
}

/// @note ディスク上で書き換わった .prefab を、シーン内のインスタンスへ反映する。
void PrefabEditSession::ProcessDiskReloads(EditorContext& ctx)
{
    if (ctx.pendingPrefabReloads.empty()) {
        return;
    }

    // 監視イベントは 1 回の保存で複数回来ることがあるので、まとめてから処理する。
    std::vector<std::string> paths;
    paths.swap(ctx.pendingPrefabReloads);
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());

    // 編集モード中は「編集面のシーン」しか開いていないので、反映する相手がいない。
    // 抜けたときに Exit が伝播する。
    if (ctx.InPrefabEditMode() || !ctx.activeScene) {
        return;
    }
    // Play 中にシーンを作り直すと実行中の状態が壊れる。
    if (ctx.playMode && !ctx.playMode->IsInEditor()) {
        return;
    }

    for (const std::string& diskPath : paths) {
        // 自分の Apply / Prefab 保存で起きた変更は、既に反映済みなので無視する。
        if (PrefabSerializer::WasSelfWrittenRecently(diskPath)) {
            continue;
        }

        const std::string relPath = NormalizeAssetPath(diskPath);
        if (PrefabSerializer::CountInstances(*ctx.activeScene, relPath) == 0) {
            continue;
        }

        const int updated = PrefabSerializer::PropagateToInstances(
            *ctx.activeScene, relPath, scene::EntityID{}, ctx.projectRoot);
        if (updated > 0) {
            // 作り直しで EntityID が変わるため、古い ID を掴んだままの選択は捨てる。
            ClearEntitySelection(ctx);
            m_hooks.markSceneDirty();
            FBZZ_LOG_INFO("Prefab changed on disk: %s (%d instance(s) updated)",
                          relPath.c_str(), updated);
        }
    }
}

void PrefabEditSession::ProcessRequests(EditorContext& ctx)
{
    ProcessDiskReloads(ctx);

    if (const auto openRequest = ctx.requests.Take<request::OpenPrefabEdit>();
        openRequest && !openRequest->path.empty()) {
        Enter(ctx, openRequest->path);
        // 開いた直後に保存/終了要求まで処理しない
        return;
    }
    if (ctx.requests.Take<request::SavePrefabEdit>()) {
        Save(ctx);
    }
    if (ctx.requests.Take<request::ClosePrefabEdit>()) {
        // 未保存の変更があるなら黙って捨てない。「戻る」だけで作業が消えるのは取り返しがつかない。
        if (ctx.prefabEditDirty) {
            const std::string name = util::path_util::GetFilename(ctx.prefabEditPath);
            ModalDialog::OpenUnsavedChanges(
                LOCT("Close Prefab"),
                "The prefab '" + name + "' has unsaved changes.",
                [this, &ctx]() {
                    if (!Save(ctx)) {
                        return false;
                    }
                    // 保存済みなので再保存はしない
                    Exit(ctx, false);
                    return true;
                },
                [this, &ctx]() { Exit(ctx, false); });
        } else {
            Exit(ctx, false);
        }
    }
}

void PrefabEditSession::DrawBar(EditorContext& ctx)
{
    if (!ctx.InPrefabEditMode()) {
        return;
    }

    // 編集モードは「今どのシーンを触っているか」の認識が最も狂いやすい。
    // 画面上部の帯で対象と戻り道を常時明示する (パンくずの役割)。
    const std::string name = util::path_util::GetFilename(ctx.prefabEditPath);

    ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorTheme::Color(ThemeColor::AccentSoft));
    ImGui::BeginChild("##prefab_edit_bar", { 0.0f, ImGui::GetFrameHeight() + 8.0f }, false);
    ImGui::Spacing();

    if (ImGui::SmallButton(LOC("< Back to Scene"))) {
        ctx.requests.Post(request::ClosePrefabEdit{});
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Return to the scene you were editing (unsaved prefab changes are lost)"));
    }

    ImGui::SameLine();
    ImGui::TextColored(EditorTheme::Color(ThemeColor::Accent), LOCT("Prefab: %s%s"),
                       name.c_str(), ctx.prefabEditDirty ? " *" : "");

    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Save Prefab"))) {
        ctx.requests.Post(request::SavePrefabEdit{});
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Write the current state back to the .prefab asset"));
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Save and Close"))) {
        ctx.requests.Post(request::SavePrefabEdit{});
        ctx.requests.Post(request::ClosePrefabEdit{});
    }

    ImGui::SameLine();
    ImGui::TextDisabled("%s", LOCT("Editing the asset itself - every instance follows on save"));

    ImGui::EndChild();
    ImGui::PopStyleColor();
}


} // namespace fbzz::editor
