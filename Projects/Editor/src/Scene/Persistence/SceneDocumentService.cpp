/// @file    SceneDocumentService.cpp
/// @brief   編集シーンの新規・開く・保存・未保存追跡・表示状態の橋渡し・ウィンドウタイトル。
/// @author  Hasegawa Jin
/// @date    2026-12-08

/// @note シーン I/O とダーティ追跡に特化する。ディスク上の書き換えへの追従は SceneDocumentService_DiskReload.cpp。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Editor/Scene/Persistence/SceneDocumentService.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Widgets/ModalDialog.hpp>
#include <Editor/UI/Widgets/FileDialog.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/Prefab/PrefabSerializer.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Engine/Core/Platform/Window.hpp>
#include <Engine/Scene/Components/UI/UICanvas.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Windows.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

const FileFilter SCENE_FILTER{ "Scene", "*.scene" };

/// @brief 拡張子がなければ ".scene" を付与する
std::string WithFbzzExtension(const std::string& path)
{
    if (path.empty() || !util::path_util::GetExtension(path).empty()) {
        return path;
    }
    return path + ".scene";
}

/// @brief Windows の 100ns 更新時刻をヘッダー非依存の整数表現へ変換する。
/// @see FILETIME structure https://learn.microsoft.com/en-us/windows/win32/api/minwinbase/ns-minwinbase-filetime
std::uint64_t ToWriteTimestamp(const FILETIME& fileTime)
{
    return (static_cast<std::uint64_t>(fileTime.dwHighDateTime) << 32)
        | fileTime.dwLowDateTime;
}

/// @brief 指定パス自身の Windows 更新時刻を取得する。
/// @note std::filesystem::file_time_type は実装依存の clock を使うため、Windows の 100ns 時刻を正本として比較する。
bool TryGetWriteTime(const std::filesystem::path& path, std::uint64_t& out)
{
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
        return false;
    }

    out = ToWriteTimestamp(info.ftLastWriteTime);
    return true;
}

/// @brief 開いたシーンの中で、アセット定義の方が新しくなっている Prefab インスタンスを揃える。
/// @note 伝播経路 (Apply / Prefab 編集の保存 / ディスク監視) は «今開いているシーン» しか 触らないため、閉じていた間に更新された .prefab は古い複製のまま焼き直される — 開くときにここで塞ぐ。作り直しは EntityID を振り直すので、シーンより後に 書かれた .prefab だけに絞り、毎回全部走らせて dirty が常態化するのを避ける。
int ReconcileStalePrefabInstances(scene::Scene& scene,
                                  const std::string& scenePath,
                                  const std::string& projectRoot)
{
    std::uint64_t sceneTime = 0;
    if (!TryGetWriteTime(util::path_util::FromUtf8(scenePath), sceneTime)) {
        return 0;
    }

    std::vector<std::string> assetPaths;
    for (const auto& gameObject : scene.GameObjects()) {
        const std::string& assetPath = gameObject.prefabAssetPath;
        if (assetPath.empty()) {
            continue;
        }
        if (std::find(assetPaths.begin(), assetPaths.end(), assetPath) != assetPaths.end()) {
            continue;
        }
        assetPaths.push_back(assetPath);
    }

    int updated = 0;
    for (const std::string& assetPath : assetPaths) {
        core::Window::LoadingScope::Pump();
        const std::string diskPath = ToProjectAssetDiskPath(projectRoot, assetPath);
        std::uint64_t assetTime = 0;
        if (!TryGetWriteTime(util::path_util::FromUtf8(diskPath), assetTime)) {
            continue;
        }
        if (assetTime <= sceneTime) {
            continue;
        }

        updated += PrefabSerializer::PropagateToInstances(
            scene, assetPath, scene::EntityID{}, projectRoot);
    }
    return updated;
}

}

/// @name シーン ダーティ追跡

/// @brief Play 中にシーンファイルを読み書きしようとしたら断る。
/// @note 走っているのはスナップショットを撮った後のシーンで、遷移していれば別のシーンファイルの 中身ですらある。currentScenePath へ書くと、開いていたシーンが丸ごと潰れる。
bool SceneDocumentService::RejectSceneIOWhilePlaying(const char* action)
{
    if (IsEditMode()) {
        return false;
    }

    std::string message = std::string(action) + ": stop play mode first";
    if (!Ctx().playSceneName.empty()) {
        message += " (running: " + Ctx().playSceneName + ")";
    }
    FBZZ_LOG_WARN("%s", message.c_str());
    Toast::Error(message);
    return true;
}

void SceneDocumentService::CaptureCleanScene()
{
    if (!Ctx().editScene) {
        m_dirtyTracker.Reset();
        Ctx().sceneDirty = false;
        return;
    }

    CacheSceneWriteTime();
    RemoveEditorHiding();
    m_dirtyTracker.CaptureClean(*Ctx().editScene, Ctx().currentScenePath);
    RestoreEditorHiding();
    Ctx().sceneDirty = m_dirtyTracker.IsDirty();
    UpdateWindowTitle();
}

void SceneDocumentService::RefreshSceneDirty()
{
    if (!Ctx().editScene || Ctx().sceneDirty || Ctx().currentScenePath.empty()) {
        return;
    }
    RemoveEditorHiding();
    const bool changed = m_dirtyTracker.Evaluate(*Ctx().editScene, Ctx().currentScenePath);
    RestoreEditorHiding();
    if (changed) {
        MarkSceneDirty();
    }
}

void SceneDocumentService::MarkSceneDirty()
{
    ++Ctx().captureRevision;
    // dirty の追跡は退避した Edit の文書に属する。一時的な Play の変更で、その保存状態を変えない。
    if (Ctx().playMode && !Ctx().playMode->IsInEditor()) {
        return;
    }
    // Prefab 編集モード中の変更は「シーン」ではなく「プレファブアセット」への変更。 ここで sceneDirty を立てると、編集面を抜けて元シーンへ戻った後も未保存扱いが残る。 退避したシーンの dirty 状態は ExitPrefabEditMode がそのまま復元する。
    if (Ctx().InPrefabEditMode()) {
        if (!Ctx().prefabEditDirty) {
            Ctx().prefabEditDirty = true;
            UpdateWindowTitle();
        }
        return;
    }

    ++m_sceneEditRevision;
    m_dirtyTracker.MarkDirty();
    if (!Ctx().sceneDirty) {
        Ctx().sceneDirty = true;
        UpdateWindowTitle();
    }
}

/// @name 未保存確認ダイアログ

void SceneDocumentService::ConfirmDiscardUnsaved(const std::string& actionName, std::function<void()> action)
{
    if (RejectWhileSceneSaving()) {
        return;
    }
    // Prefab 編集モード中はシーンの新規作成 / 差し替えを受け付けない。m_scene の中身を 作り替えると、入っているプレファブと退避してあるシーンを取り違えて壊すため。
    if (Ctx().InPrefabEditMode()) {
        FBZZ_LOG_WARN("%s: close the prefab edit mode first", actionName.c_str());
        return;
    }

    const bool assetsDirty = AssetDirtyRegistry::HasAny();
    if (!Ctx().sceneDirty && !assetsDirty) {
        if (action) {
            action();
        }
        return;
    }

    std::string msg;
    if (Ctx().sceneDirty) {
        msg += "The current scene has unsaved changes.";
    }
    if (assetsDirty) {
        if (!msg.empty()) {
            msg += "\n\n";
        }
        const auto& dirty = AssetDirtyRegistry::GetAll();
        msg += "Unsaved asset(s): " + std::to_string(static_cast<int>(dirty.size()));
        for (const auto& a : dirty) {
            msg += "\n  [" + a.typeLabel + "] " + a.displayPath;
        }
    }

    ModalDialog::OpenUnsavedChanges(actionName, msg,
        [this, action]() {
            if (AssetDirtyRegistry::SaveAll() != 0 || AssetDirtyRegistry::HasAny()) {
                Toast::Error(LOCT("Some assets could not be saved. Retry or cancel to keep editing."));
                return false;
            }
            if (Ctx().sceneDirty) {
                return SaveScene(true, action);
            }
            if (action) {
                action();
            }
            return true;
        },
        [action]() {
            AssetDirtyRegistry::DiscardAll();
            if (action) {
                action();
            }
        });
}

/// @name 新規シーン

void SceneDocumentService::NewScene()
{
    if (!Ctx().editScene) {
        return;
    }
    if (RejectWhileSceneSaving()) {
        return;
    }
    if (RejectSceneIOWhilePlaying("New Scene")) {
        return;
    }
    Ctx().editScene->Clear();
    Undo().Clear();
    ClearEntitySelection(Ctx());
    Ctx().graphLayouts.clear();
    Ctx().editorHiddenGuids.clear();
    // ロックは EntityID で覚えている。新しいシーンは同じ番号を配り直すので、 残したままだと「まだ何も触っていないのに選べないオブジェクト」ができる。
    Ctx().lockedEntities.clear();
    Ctx().editorSceneState.Clear();
    RebuildEditorUi();
    Settings().sceneFile.lastPath.clear();
    Ctx().currentScenePath.clear();
    m_lastSceneWriteTime = 0;
    CaptureCleanScene();
    FBZZ_LOG_INFO("New scene created");
}

void SceneDocumentService::RequestNewScene()
{
    ConfirmDiscardUnsaved("New Scene", [this]() { NewScene(); });
}

/// @name シーンを開く

void SceneDocumentService::RequestOpenSceneFromDialog()
{
    ConfirmDiscardUnsaved("Open Scene", [this]() { OpenSceneFromDialog(); });
}

void SceneDocumentService::RequestOpenScenePath(const std::string& path)
{
    ConfirmDiscardUnsaved("Open Scene", [this, path]() { OpenScenePath(path); });
}

bool SceneDocumentService::OpenSceneFromDialog()
{
    if (!Ctx().editScene) {
        return false;
    }

    std::string path;
    if (!FileDialog::OpenFile(m_hooks.hwnd, { SCENE_FILTER }, path)) {
        return false;
    }
    return OpenScenePath(path);
}

bool SceneDocumentService::OpenScenePath(const std::string& path)
{
    if (!Ctx().editScene || path.empty()) {
        return false;
    }
    if (RejectWhileSceneSaving()) {
        return false;
    }
    if (RejectSceneIOWhilePlaying("Open Scene")) {
        return false;
    }

    // ウィンドウが無い (テスト) ときは読み込み中表示を省く。
    std::optional<core::Window::LoadingScope> loading;
    if (m_hooks.window) {
        loading.emplace(*m_hooks.window, L"Loading " + util::StringUtils::ToWide(util::path_util::GetFilename(path)));
    }
    if (!SceneIO::Load(*Ctx().editScene, path, &core::Window::LoadingScope::Pump)) {
        FBZZ_LOG_ERROR("Open scene failed: %s", path.c_str());
        return false;
    }
    // SceneSerializer はローカル position のみ復元し worldPosition はゼロのまま。 次フレームの TransformEditorPreview まで待つと 1 フレーム間オブジェクトが 原点に表示されるため、ここで即時フラッシュして最初のフレームも正しくする。
    scene::FlushWorldTransforms(*Ctx().editScene);

    // Undo コマンドは読込前シーンの EntityID と状態を保持するため、 別シーンへ持ち越さず読込成功時点で破棄する。
    Undo().Clear();
    Settings().sceneFile.lastPath = path;
    Ctx().currentScenePath = path;
    ClearEntitySelection(Ctx());
    ApplyViewState();
    RebuildEditorUi();
    core::Window::LoadingScope::Pump();
    CaptureCleanScene();
    CaptureDiskStamp();

    // 閉じている間に更新された .prefab をここで取り込む。 清書後の状態を基準に採ってから走らせるので、揃え直した結果はそのまま 「ディスクとは違う = 保存が要る」として出る。
    if (const int updated =
            ReconcileStalePrefabInstances(*Ctx().editScene, path, Ctx().projectRoot);
        updated > 0) {
        scene::FlushWorldTransforms(*Ctx().editScene);
        ClearEntitySelection(Ctx());
        RebuildEditorUi();
        MarkSceneDirty();
        Toast::Info(LOCT("Prefab updated: ") + std::to_string(updated) + " instance(s)");
        FBZZ_LOG_INFO("Opened scene: prefab assets were newer; %d instance(s) updated", updated);
    }

    AddRecentScene(path);
    Toast::Info(LOCT("Opened: ") + util::path_util::GetFilename(path));
    FBZZ_LOG_INFO("Opened scene: %s", path.c_str());
    return true;
}

/// @name シーンを保存

bool SceneDocumentService::SaveScene(bool background, std::function<void()> afterSave)
{
    if (!Ctx().editScene) {
        return false;
    }
    if (RejectWhileSceneSaving()) {
        return false;
    }
    if (RejectSceneIOWhilePlaying("Save Scene")) {
        return false;
    }
    // Prefab 編集モード中は m_scene の中身がプレファブなので、シーンとして保存すると 元のシーンファイルをプレファブの内容で上書きしてしまう。Ctrl+S は反射で押されるため、 ここで止めて「プレファブを保存」へ同じキーのまま読み替える。
    if (Ctx().InPrefabEditMode()) {
        return SavePrefabEditHook();
    }
    if (Settings().sceneFile.lastPath.empty()) {
        return SaveSceneAsDialog(background, std::move(afterSave));
    }

    // 読み込んだ後に他人 (AI・外部エディタ・git) がファイルを書いていたら、黙って 踏まない。Ctrl+S は反射で押される操作なので、ここで止めないと相手の編集が 一度も画面に出ないまま消える。
    if (IsStaleOnDisk()) {
        m_staleSaveConfirmPending = true;
        return false;
    }

    return StartSceneSave(Settings().sceneFile.lastPath, {.background = background}, std::move(afterSave));
}

bool SceneDocumentService::SaveSceneAsDialog(bool background, std::function<void()> afterSave)
{
    if (!Ctx().editScene || RejectWhileSceneSaving()) {
        return false;
    }

    std::string path;
    if (!FileDialog::SaveFile(m_hooks.hwnd, { SCENE_FILTER }, path)) {
        return false;
    }
    return SaveScenePath(path, background, std::move(afterSave));
}

/// @brief 指定パスへ保存する実体。ダイアログ経由と AI (Command Bus の scene.save) が共有する。
/// @note 保存は「書き出す」だけでは終わらず、lastScenePath / currentScenePath の更新、 クリーン状態の再取得、Recent への追加までが 1 つの操作。書き出しだけ真似ると、 保存したのに dirty のままという食い違いが残る。
bool SceneDocumentService::SaveScenePath(const std::string& requestedPath, bool background, std::function<void()> afterSave)
{
    if (!Ctx().editScene || requestedPath.empty()) {
        return false;
    }
    if (RejectWhileSceneSaving()) {
        return false;
    }
    if (RejectSceneIOWhilePlaying("Save Scene")) {
        return false;
    }
    const std::string path = WithFbzzExtension(requestedPath);

    // 別名保存は衝突しない。同じファイルを上書きするときだけ、読み込み後に他人が 書いていないかを見る。モーダルは出さない — この関数は AI (scene.save) も通り、 クリック待ちにするとバスの drain が止まるため、黙って踏むより失敗を返す。
    if (util::path_util::SamePathText(path, Ctx().currentScenePath) && IsStaleOnDisk()) {
        FBZZ_LOG_ERROR("Save refused: %s changed on disk after it was opened. "
                       "Reload it, or save through Ctrl+S to choose which version wins.",
                       util::path_util::GetFilename(path).c_str());
        Toast::Error(LOCT("Save refused: ") + util::path_util::GetFilename(path) +
                     " changed on disk");
        return false;
    }

    return StartSceneSave(path, {.background = background}, std::move(afterSave));
}

bool SceneDocumentService::RejectWhileSceneSaving()
{
    // RejectWhileSceneSaving: メインスレッドから呼ばれ、バックグラウンドの保存が走っている間は、新しい保存や読み込みを断る。
    // result.valid() は「保存ワーカーを起動済みで、まだ結果を回収していない」を表す。
    // 同じファイルへ 2 本の書き込みが重なる (片方の内容が消える・壊れる) のを避けるための入口の関門である。
    if (!m_pendingSceneSave.result.valid()) {
        return false;
    }
    Toast::Info(LOCT("Scene save is in progress."));
    return true;
}

bool SceneDocumentService::StartSceneSave(const std::string& path, const SceneSaveOptions& options, std::function<void()> afterSave)
{
    // StartSceneSave: メインスレッドから呼ばれ、シーンを保存する。保存は 2 段に分かれている。
    // 前半 (メインスレッド): シーンとエディターのメタデータを、書き出す文字列の素になる値として確定する (PrepareSave)。ここで Scene を読むので、必ずメインスレッドで行う。
    // 後半 (background なら TaskSystem のワーカー): 確定した値だけを使ってファイルへ書く。後半は Scene を触らないので、メインがその後シーンを編集しても競合しない設計である (前提: PrepareSave が返す関数が Scene への参照を保持しない。この前提は SceneSerializer::PrepareSave 側で保たれている必要がある)。
    // background でなければ (または準備に失敗したら) 同じスレッドで書き、その場で結果を反映する。
    const bool backup = options.backup;
    const bool background = options.background;
    FBZZ_PROFILE_SCOPE("SceneSave::Capture");
    const auto expectedWriteTime = backup ? std::nullopt : std::optional{
        util::file_io::LastWriteTime(util::path_util::FromUtf8(path))};
    // ここから RestoreEditorHiding までが「シーンの状態を確定する」区間。エディター用の一時的な非表示を外してから採取し、すぐ戻す。ワーカーが走る前に終わらせる。
    CaptureViewState();
    RemoveEditorHiding();
    auto save = SceneIO::PrepareSave(*Ctx().editScene, path, backup, expectedWriteTime);
    RestoreEditorHiding();
    // 採取した時点の編集リビジョンを控える。ワーカーが書いている間にユーザーが編集を続けても、保存完了時に「保存後に新しい編集があった」と判定して、dirty のまま残すための印になる。
    const auto editRevision = m_sceneEditRevision;
    const auto undoRevision = Undo().GetRevision();
    if (!save || !background) {
        const auto result = save ? save() : SceneSaveResult{};
        const bool succeeded = FinishSceneSave(path, backup, editRevision, undoRevision, result);
        if (succeeded && afterSave) {
            afterSave();
        }
        return succeeded;
    }
    // ワーカーを起動し、結果を受け取る future を保存の控えへ入れる。save (確定済みの値を持つ関数) の所有権はワーカーへ move され、メインは以降 触らない。
    // ワーカーが書くのはファイル (と SceneSaveResult の戻り値) だけで、m_ や Ctx() の状態は更新しない。それらはワーカーの完了後に、メインが PollSave → FinishSceneSave で更新する。
    // これ以後、m_pendingSceneSave を読み書きするのはメインスレッドだけである。
    m_pendingSceneSave = {TaskSystem::Submit(std::move(save)), path, std::move(afterSave),
                          editRevision, undoRevision, backup};
    if (!backup) {
        Toast::Info(LOCT("Saving: ") + util::path_util::GetFilename(path));
    }
    return true;
}

void SceneDocumentService::PollSave()
{
    // PollSave: メインスレッドで毎フレーム呼ばれ、バックグラウンド保存の完了を回収する。
    // 待たずに調べる (wait_for(0 秒))。終わっていれば get() で結果を受け取り、保存後の状態更新 (dirty の更新・タイトル・最近のシーン) をメインスレッドで行う。
    // ワーカーとの受け渡しは future だけで、ロックは要らない。
    if (!m_pendingSceneSave.result.valid() ||
        // まだ書き込み中なら今フレームは何もしない。UI を止めないため、wait() ではなく wait_for(0) を使う。
        m_pendingSceneSave.result.wait_for(std::chrono::seconds{0}) != std::future_status::ready) {
        return;
    }
    // 控えを取り出して、メンバーを空にする。これで afterSave の中から新しい保存を始めても、完了済みの控えと混ざらない (valid() も false になり、保存の関門が開く)。
    auto pending = std::exchange(m_pendingSceneSave, {});
    if (FinishSceneSave(pending.path, pending.backup, pending.editRevision,
                        // get() は完了済みなので待たずに戻る。get() の後は、ワーカーの書き込み結果を安全に読める。
                        pending.undoRevision, pending.result.get()) && pending.afterSave) {
        if (!Ctx().sceneDirty && !AssetDirtyRegistry::HasAny()) {
            pending.afterSave();
        } else {
            Toast::Info(LOCT("New edits arrived during saving. Save them before continuing."));
        }
    }
}

bool SceneDocumentService::FinishSceneSave(const std::string& path, bool backup, uint64_t editRevision,
                                std::size_t undoRevision, const SceneSaveResult& result)
{
    if (backup) {
        if (result.succeeded) {
            if (m_hooks.backupSaved) {
                m_hooks.backupSaved();
            }
            Toast::Push(Toast::Level::Info, "Auto-saved (backup in Library/AutoSave)", 2.5f);
        } else {
            Toast::Error(LOCT("Auto-save failed. See Console."));
            FBZZ_LOG_WARN("AutoSave failed: %s", path.c_str());
        }
        return result.succeeded;
    }
    if (!result.succeeded) {
        if (result.writeTime != std::filesystem::file_time_type{} &&
            util::path_util::SamePathText(path, Ctx().currentScenePath)) {
            m_sceneDiskStamp = result.writeTime;
            m_sceneDiskStampValid = true;
            CacheSceneWriteTime();
        }
        const char* reason = result.diskChanged ? "file changed on disk" : "could not write scene or metadata";
        FBZZ_LOG_ERROR("Save scene failed (%s): %s", reason, path.c_str());
        Toast::Error(std::string("Save failed: ") + reason);
        return false;
    }
    Settings().sceneFile.lastPath = path;
    Ctx().currentScenePath = path;
    m_sceneDiskStamp = result.writeTime;
    m_sceneDiskStampValid = result.writeTime != std::filesystem::file_time_type{};
    m_sceneDiskChanged = false;
    CacheSceneWriteTime();
    m_dirtyTracker.CaptureCleanHash(result.contentHash);
    Ctx().sceneDirty = m_sceneEditRevision != editRevision || Undo().GetRevision() != undoRevision;
    if (Ctx().sceneDirty) {
        m_dirtyTracker.MarkDirty();
    }
    UpdateWindowTitle();
    if (m_hooks.sceneSaved) {
        m_hooks.sceneSaved();
    }
    AddRecentScene(path);
    Toast::Success(LOCT("Saved: ") + util::path_util::GetFilename(path));
    FBZZ_LOG_INFO("Saved scene: %s", path.c_str());
    return true;
}

/// @name 最近開いたシーン

void SceneDocumentService::AddRecentScene(const std::string& path)
{
    if (path.empty()) {
        return;
    }
    auto& recent = Settings().sceneFile.recent;
    // 同一パス (大小・区切り無視) を除去してから先頭へ差し込む。
    recent.erase(std::remove_if(recent.begin(), recent.end(),
        [&](const std::string& p) { return util::path_util::SamePathText(p, path); }),
        recent.end());
    recent.insert(recent.begin(), path);
    if (static_cast<int>(recent.size()) > SceneFileSettings::kMaxRecent) {
        recent.resize(SceneFileSettings::kMaxRecent);
    }
}

/// @name オートセーブからの復元

/// @brief クラッシュ復旧で選ばれた中間ファイルから、編集シーンを復元する。
/// @note 成功したら未保存状態にして保存を促す。成否の通知と記録もここで行う。
void SceneDocumentService::RestoreAutoSavedScene(const std::string& autosavePath)
{
    if (!Ctx().editScene) {
        return;
    }
    // ウィンドウが無い (テスト) ときは読み込み中表示を省く。
    std::optional<core::Window::LoadingScope> loading;
    if (m_hooks.window) {
        loading.emplace(*m_hooks.window, L"Recovering scene");
    }
    if (!SceneIO::Load(*Ctx().editScene, autosavePath, &core::Window::LoadingScope::Pump)) {
        Toast::Error(LOCT("Failed to load auto-saved scene"));
        return;
    }

    scene::FlushWorldTransforms(*Ctx().editScene);
    Undo().Clear();
    ClearEntitySelection(Ctx());
    ApplyViewState();
    RebuildEditorUi();
    // 復旧直後は未保存状態にして、ユーザーに保存を促す。
    MarkSceneDirty();
    Toast::Success(LOCT("Recovered auto-saved scene"));
    FBZZ_LOG_INFO("CrashRecovery: restored %s", autosavePath.c_str());
}

/// @name アプリケーション終了リクエスト

void SceneDocumentService::RequestExit()
{
    ConfirmDiscardUnsaved("Exit", []() { PostQuitMessage(0); });
}

/// @name ホットリロード

void SceneDocumentService::CacheSceneWriteTime()
{
    if (Settings().sceneFile.lastPath.empty()) {
        return;
    }
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (GetFileAttributesExA(Settings().sceneFile.lastPath.c_str(), GetFileExInfoStandard, &info)) {
        m_lastSceneWriteTime = ToWriteTimestamp(info.ftLastWriteTime);
    }
}

void SceneDocumentService::PollSceneFileHotReload()
{
    if (m_pendingSceneSave.result.valid()) {
        return;
    }
    if (Settings().sceneFile.lastPath.empty() || !Ctx().editScene) {
        return;
    }
    if (Ctx().playMode && !Ctx().playMode->IsInEditor()) {
        return;
    }

    FBZZ_PROFILE_SCOPE("HotReload::Scene");
    WIN32_FILE_ATTRIBUTE_DATA info{};
    if (!GetFileAttributesExA(Settings().sceneFile.lastPath.c_str(), GetFileExInfoStandard, &info)) {
        return;
    }

    const std::uint64_t ft = ToWriteTimestamp(info.ftLastWriteTime);
    if (m_lastSceneWriteTime == 0) {
        m_lastSceneWriteTime = ft;
        return;
    }

    if (ft != m_lastSceneWriteTime) {
        m_lastSceneWriteTime = ft;
        // ウィンドウが無い (テスト) ときは読み込み中表示を省く。
        std::optional<core::Window::LoadingScope> loading;
        if (m_hooks.window) {
            loading.emplace(*m_hooks.window, L"Reloading scene");
        }
        if (!SceneIO::Load(*Ctx().editScene, Settings().sceneFile.lastPath, &core::Window::LoadingScope::Pump))
            FBZZ_LOG_WARN("Hot reload failed: %s", Settings().sceneFile.lastPath.c_str());
        else {
            ClearEntitySelection(Ctx());
            ApplyViewState();
            RebuildEditorUi();
            CaptureCleanScene();
            FBZZ_LOG_INFO("Hot reloaded: %s", Settings().sceneFile.lastPath.c_str());
        }
    }
}

/// @name エディタ専用非表示の一時解除 / 再適用

void SceneDocumentService::RemoveEditorHiding()
{
    if (!Ctx().activeScene || Ctx().editorHiddenGuids.empty()) {
        return;
    }
    for (auto& go : Ctx().activeScene->GameObjects())
        if (const auto found = Ctx().editorHiddenGuids.find(go.instanceId); found != Ctx().editorHiddenGuids.end()) {
            go.SetActive(found->second);
        }
}

void SceneDocumentService::RestoreEditorHiding()
{
    if (!Ctx().activeScene || Ctx().editorHiddenGuids.empty()) {
        return;
    }
    for (auto& go : Ctx().activeScene->GameObjects())
        if (Ctx().editorHiddenGuids.contains(go.instanceId)) {
            go.SetActive(false);
        }
}

void SceneDocumentService::CaptureViewState()
{
    EditorSceneState::InstanceIds hidden;
    hidden.reserve(Ctx().editorHiddenGuids.size());
    for (const auto& [guid, wasActive] : Ctx().editorHiddenGuids) {
        (void)wasActive;
        hidden.push_back(guid);
    }
    // 保存順が毎回変わると .meta の差分が無意味に膨らむ (unordered_map の走査順は不定)。
    std::sort(hidden.begin(), hidden.end());
    Ctx().editorSceneState.SetHiddenObjects(std::move(hidden));

    EditorSceneState::InstanceIds locked;
    if (Ctx().activeScene) {
        locked.reserve(Ctx().lockedEntities.size());
        for (const scene::EntityID id : Ctx().lockedEntities)
            if (const auto* go = Ctx().activeScene->GetGameObject(id)) {
                locked.push_back(go->instanceId);
            }
        std::sort(locked.begin(), locked.end());
    }
    Ctx().editorSceneState.SetLockedObjects(std::move(locked));
}

void SceneDocumentService::ApplyViewState()
{
    Ctx().editorHiddenGuids.clear();
    Ctx().lockedEntities.clear();
    if (!Ctx().activeScene) {
        return;
    }

    const auto& hidden = Ctx().editorSceneState.GetHiddenObjects();
    const auto& locked = Ctx().editorSceneState.GetLockedObjects();
    if (hidden.empty() && locked.empty()) {
        return;
    }

    std::unordered_map<std::string_view, scene::GameObject*> byGuid;
    for (const auto& guid : hidden)
        if (!guid.empty()) {
            byGuid.try_emplace(guid, nullptr);
        }
    for (const auto& guid : locked)
        if (!guid.empty()) {
            byGuid.try_emplace(guid, nullptr);
        }
    for (auto& object : Ctx().activeScene->GameObjects()) {
        const auto entry = byGuid.find(object.instanceId);
        if (entry != byGuid.end() && !entry->second) {
            entry->second = &object;
        }
    }

    // .scene には非表示を解除した状態の activeSelf が入っている (Save 前に RemoveEditorHiding が戻す)。つまり「隠す前の値」はいま読んだ値そのもの。
    for (const auto& guid : hidden) {
        const auto entry = byGuid.find(guid);
        if (entry == byGuid.end() || !entry->second) {
            continue;
        }
        auto& object = *entry->second;
        Ctx().editorHiddenGuids.try_emplace(guid, object.activeSelf());
        object.SetActive(false);
    }
    for (const auto& guid : locked) {
        const auto entry = byGuid.find(guid);
        if (entry != byGuid.end() && entry->second) {
            Ctx().lockedEntities.push_back(entry->second->GetID());
        }
    }
}

/// @name Bind 済みの状態への入口

EditorContext& SceneDocumentService::Ctx() const
{
    return *m_hooks.ctx;
}

EditorSettings& SceneDocumentService::Settings() const
{
    return *m_hooks.settings;
}

UndoStack& SceneDocumentService::Undo() const
{
    return *m_hooks.undoStack;
}

bool SceneDocumentService::IsEditMode() const
{
    if (!m_hooks.ctx->playMode) {
        return true;
    }
    return m_hooks.ctx->playMode->IsInEditor();
}

bool SceneDocumentService::SavePrefabEditHook() const
{
    if (!m_hooks.savePrefabEdit) {
        return false;
    }
    return m_hooks.savePrefabEdit();
}

/// @name 保存の補助

bool SceneDocumentService::StartBackup(const std::string& path)
{
    // StartBackup: 自動保存 (バックアップ)。メインスレッドから呼ばれ、書き込みは必ずバックグラウンドで行う。
    // 通常の保存と同じ控え (m_pendingSceneSave) を使うので、バックアップの最中は通常の保存も断られる (RejectWhileSceneSaving)。
    return StartSceneSave(path, {.backup = true, .background = true});
}

void SceneDocumentService::WaitForPendingSave()
{
    // WaitForPendingSave: メインスレッドで、終了時などに呼ばれ、走っている保存が終わるまで待つ。
    // 待つ (眠る) のはメインスレッド、起こすのはワーカーの終了 (future が ready になること)。保存が途中のままプロセスを終えるとシーンファイルが壊れうるので、ここで必ず待つ。
    // future の wait() は偽の起床 (通知が無いのに起きること) を内部で処理済みで、完了するまで戻らない。
    if (!m_pendingSceneSave.result.valid()) {
        return;
    }
    // 終了中なので、保存後に続ける操作は捨てて書き込みだけを済ませる。
    // 終了中なので、保存の後に続ける操作 (例: 別のシーンを開く) は実行せず、書き込みだけを済ませる。
    m_pendingSceneSave.afterSave = {};
    // ワーカーが書き終わるまで待つ。この間メインは止まるが、終了処理なので許容する。
    m_pendingSceneSave.result.wait();
    PollSave();
}

/// @name プロジェクトを開いた直後のシーン

bool SceneDocumentService::LoadInitialScene(const std::string& path)
{
    // ウィンドウが無い (テスト) ときは読み込み中表示を省く。
    std::optional<core::Window::LoadingScope> loading;
    if (m_hooks.window) {
        loading.emplace(*m_hooks.window, L"Loading " + util::StringUtils::ToWide(util::path_util::GetFilename(path)));
    }
    if (!SceneIO::Load(*Ctx().editScene, path, &core::Window::LoadingScope::Pump)) {
        FBZZ_LOG_ERROR("Open project scene failed: %s", path.c_str());
        return false;
    }
    // SceneSerializer はローカル position のみ復元し worldPosition はゼロのまま。
    // OnInit の WarmupRenderResources がスケジューラより前に描画するため、
    // ここで即時フラッシュしてロード直後の最初のフレームも正しい位置で表示する。
    scene::FlushWorldTransforms(*Ctx().editScene);
    Settings().sceneFile.lastPath = path;
    Ctx().currentScenePath = path;
    ClearEntitySelection(Ctx());
    ApplyViewState();
    RebuildEditorUi();
    core::Window::LoadingScope::Pump();
    CaptureCleanScene();
    return true;
}

/// @name 編集対象の表示

namespace {

/// @brief Editor が UI 編集の対象にできる Canvas か (画面に重なる描画モードで有効なもの)。
bool IsSceneDocumentEditorUICanvas(const scene::UICanvas& canvas)
{
    return canvas.enabled
        && (canvas.renderMode == scene::UIRenderMode::ScreenSpaceOverlay
            || canvas.renderMode == scene::UIRenderMode::ScreenSpaceCamera);
}

} // namespace

void SceneDocumentService::RebuildEditorUi()
{
    // UI Viewport の編集対象は EditorContext の一時状態であり、.fbzz には保存しない。
    // シーン読込直後に Scene 内の UICanvas から復元しないと、初回表示で UI 編集ガイドや
    // pick 対象が前シーンの無効 ID のままになり、Canvas をクリックするまで再構築されない。
    Ctx().activeUICanvas = scene::EntityID::INVALID;
    if (!Ctx().activeScene) {
        return;
    }

    for (auto& go : Ctx().activeScene->GameObjects()) {
        auto* canvas = go.GetComponent<scene::UICanvas>();
        if (!canvas || !IsSceneDocumentEditorUICanvas(*canvas)) {
            continue;
        }

        Ctx().activeUICanvas = go.GetID();
        FBZZ_LOG_DEBUG("EditorUI: active Canvas restored from scene data");
        return;
    }
}

/// @name ウィンドウタイトル

void SceneDocumentService::UpdateWindowTitle()
{
    if (!m_hooks.hwnd) {
        return;
    }

    // Prefab 編集モード中は編集対象がシーンではなくアセットなので、タイトルもそちらを出す。
    // タイトルバーがシーン名のままだと、編集モードに入っていることを見落として
    // 「シーンを壊してしまった」と誤解する。
    const bool inPrefabEdit = Ctx().InPrefabEditMode();
    const std::string displayName = inPrefabEdit
        ? util::path_util::GetFilename(Ctx().prefabEditPath)
        : (Ctx().currentScenePath.empty()
               ? "Untitled"
               : util::path_util::GetFilename(Ctx().currentScenePath));
    const bool dirty = inPrefabEdit ? Ctx().prefabEditDirty : Ctx().sceneDirty;

    // Play 中は「開いているシーン」と「走っているシーン」が食い違いうる。遷移したなら
    // 走っている方の名前も出す。保存先は常に開いている方であることを見失わせない。
    std::string playTag;
    if (Ctx().playMode && Ctx().playMode->GetState() != PlayState::Editor) {
        playTag = (Ctx().playMode->GetState() == PlayState::Paused) ? " [Paused" : " [Playing";
        if (!Ctx().playSceneName.empty()) {
            playTag += ": " + Ctx().playSceneName;
        }
        playTag += "]";
    }

    // 変化検知のキーにはモードを含める (同名でもモードが違えば描き直す)。
    const std::string titleKey =
        (inPrefabEdit ? "prefab:" : "scene:") +
        (inPrefabEdit ? Ctx().prefabEditPath : Ctx().currentScenePath) + playTag;

    if (m_titleInitialized &&
        m_lastTitleDirty     == dirty &&
        m_lastTitleScenePath == titleKey) {
        return;
    }

    m_titleInitialized   = true;
    m_lastTitleDirty     = dirty;
    m_lastTitleScenePath = titleKey;

    std::string title = inPrefabEdit
        ? "FBZZ Editor - [Prefab] " + displayName
        : "FBZZ Editor - " + displayName;
    if (dirty) {
        title += "*";
    }
    title += playTag;
    // 使用中の描画バックエンド (DirectX 11/12) をタイトルに付す。app 起動時に付けた
    // タイトルは本メソッドで上書きされるため、ここでも同じタグを付け直す。バックエンド名は
    // IRenderer 抽象越しに取得しダウンキャストしない。
    if (Ctx().renderer) {
        title += std::string(" [") + Ctx().renderer->GetBackendName() + "]";
    }
    if (m_hooks.window) {
        m_hooks.window->SetTitle(util::StringUtils::ToWide(title));
    }
}

} // namespace fbzz::editor
