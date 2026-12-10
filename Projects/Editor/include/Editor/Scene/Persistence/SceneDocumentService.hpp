/// @file    SceneDocumentService.hpp
/// @brief   編集シーンの文書としての扱い。新規・開く・保存・未保存追跡・ディスク上の書き換えへの追従・ウィンドウタイトルを担う。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Editor/Scene/Persistence/SceneDirtyTracker.hpp>
#include <Editor/Scene/Persistence/SceneIO.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <string>
#include <utility>

struct HWND__;

namespace fbzz::core { class Window; }

namespace fbzz::editor {

struct EditorContext;
struct EditorSettings;
class UndoStack;

/// @brief SceneDocumentService が Editor の他の部品へ届くための呼び出し口。借用するものはすべて SceneDocumentService より長く生きる。
struct SceneDocumentHooks {
    EditorContext*  ctx = nullptr; ///< 編集シーン・現在のシーンパス・未保存状態・Undo 履歴を持つ Editor 状態。必須。
    UndoStack*      undoStack = nullptr; ///< 編集側の Undo 履歴。Play 中に EditorContext の履歴が差し替わっても、保存とシーン差し替えはこちらを見る。必須。
    EditorSettings* settings = nullptr; ///< 最後に開いたシーンと最近のシーン一覧の書き込み先。必須。
    core::Window*   window = nullptr; ///< 読み込み中の表示とタイトルの更新に使うウィンドウ。無ければタイトルは更新しない。
    HWND__*         hwnd = nullptr; ///< ファイルダイアログの親ウィンドウ。
    std::function<bool()> savePrefabEdit; ///< Prefab 編集モード中の保存。Ctrl+S をシーン保存ではなくこちらへ読み替える。空なら false 扱い。
    std::function<void()> backupSaved; ///< 中間退避の書き出しが成功した直後。生存印を更新する。空なら何もしない。
    std::function<void()> sceneSaved; ///< シーンの保存が成功した直後。ProjectSettings の保存など、保存に連動する処理。空なら何もしない。
};

/// @brief 編集シーンを「文書」として扱う。Play・Prefab 編集・オートセーブ・プロジェクトの開閉は、この窓口を通してシーンの入出力と未保存状態へ触れる。
/// @note EditorApp が所有する。保存の完了を待つ非同期の状態 (PendingSceneSave) と、ディスク上の更新時刻の控えもここが持つ。
class SceneDocumentService {
public:
    /// @brief 呼び出し口を結ぶ。以降の API はこれを済ませてから呼ぶ。
    /// @param[in] hooks 借用する Editor 状態と、保存に連動する処理。
    void Bind(SceneDocumentHooks hooks) { m_hooks = std::move(hooks); }

    /// @name 新規・開く
    /// @{
    /// @brief 未保存の変更を確認してから新規シーンを作る。
    void RequestNewScene();
    /// @brief 未保存の変更を確認してから、ダイアログで選んだシーンを開く。
    void RequestOpenSceneFromDialog();
    /// @brief 未保存の変更を確認してから、指定したシーンを開く。
    /// @param[in] path 開くシーンファイルのパス。
    void RequestOpenScenePath(const std::string& path);
    /// @brief 確認なしで新規シーンを作る。Play 中・保存中は何もしない。
    void NewScene();
    /// @brief 確認なしでダイアログのシーンを開く。
    /// @return 開けたら true。
    bool OpenSceneFromDialog();
    /// @brief 確認なしで指定シーンを開く。Undo 履歴・選択・未保存状態・Recent まで一括で更新する。
    /// @param[in] path 開くシーンファイルのパス。
    /// @return 開けたら true。Play 中・保存中・読み込み失敗では false。
    bool OpenScenePath(const std::string& path);
    /// @brief プロジェクトを開いた直後の初期シーンを読み込む。Recent への追加や通知は行わない。
    /// @param[in] path 開くシーンファイルのパス。
    /// @return 読み込めたら true。
    bool LoadInitialScene(const std::string& path);
    /// @brief クラッシュ復旧で選ばれた中間ファイルから編集シーンを復元し、未保存状態にする。
    /// @param[in] autosavePath 復元する中間ファイルのパス。
    void RestoreAutoSavedScene(const std::string& autosavePath);
    /// @}

    /// @name 保存
    /// @{
    /// @brief 現在のシーンパスへ保存する。パスが未定ならダイアログを出す。
    /// @param[in] background true なら書き出しを別スレッドへ回す。
    /// @param[in] afterSave 保存が済んでから続ける操作。無ければ空。
    /// @return 保存を始められたら true。
    bool SaveScene(bool background = false, std::function<void()> afterSave = {});
    /// @brief 保存先をダイアログで選んで保存する。
    bool SaveSceneAsDialog(bool background, std::function<void()> afterSave = {});
    /// @brief 指定パスへ保存する。ダイアログ経由と AI (scene.save) が共有する。
    /// @param[in] requestedPath 保存先。拡張子が無ければ .scene を付ける。
    bool SaveScenePath(const std::string& requestedPath, bool background = false, std::function<void()> afterSave = {});
    /// @brief 本体のシーンパスと未保存状態を変えずに、中間ファイルへ非同期で書く。
    /// @param[in] path 中間ファイルのパス。
    /// @return 書き始められたら true。
    bool StartBackup(const std::string& path);
    /// @brief 非同期保存の完了を確かめ、済んでいれば後処理を行う。毎フレーム呼ぶ。
    void PollSave();
    /// @brief 進行中の保存を、後続操作を捨てて待ち切る。終了時に使う。
    void WaitForPendingSave();
    /// @return 非同期のシーン保存が進行中か。
    [[nodiscard]] bool IsSaving() const { return m_pendingSceneSave.result.valid(); }
    /// @brief 保存中なら通知して true を返す。保存中はシーンの差し替えを始めない。
    bool RejectWhileSceneSaving();
    /// @brief 未保存の変更 (シーンとアセット) を確認してから操作を実行する。
    /// @param[in] actionName 確認ダイアログに出す操作名。
    /// @param[in] action 続ける操作。
    void ConfirmDiscardUnsaved(const std::string& actionName, std::function<void()> action);
    /// @brief 未保存の変更を確認してから Editor を終了する。
    void RequestExit();
    /// @}

    /// @name 未保存状態・表示状態
    /// @{
    /// @brief 現在のシーンを保存済みの基準として採り直す。
    void CaptureCleanScene();
    /// @brief 外部から見えない変更が無いかを調べ、あれば未保存にする。Standalone Play の前に呼ぶ。
    void RefreshSceneDirty();
    /// @brief 編集があったことを記録する。Play 中は何もせず、Prefab 編集中は Prefab 側の未保存にする。
    void MarkSceneDirty();
    /// @brief Play・保存の前に、editor-only の非表示を一時的に外す。
    void RemoveEditorHiding();
    /// @brief RemoveEditorHiding で外した非表示を再び適用する。
    void RestoreEditorHiding();
    /// @brief 非表示とロックをシーンのサイドカー (.meta) へ書き出す。
    void CaptureViewState();
    /// @brief サイドカーから非表示とロックを復元する。
    void ApplyViewState();
    /// @brief 読み込んだシーンの UICanvas から、UI 編集の対象を復元する。
    void RebuildEditorUi();
    /// @brief シーン名・未保存印・Play 状態をウィンドウタイトルへ反映する。前回と同じ内容なら何もしない。
    void UpdateWindowTitle();
    /// @}

    /// @name ディスク上の書き換えへの追従
    /// @{
    /// @brief 現在のシーンファイルの更新時刻を控える。開いた直後と保存直後に呼ぶ。
    void CaptureDiskStamp();
    /// @return 控えた時刻とディスクの現在値が食い違うか (自分以外が書いたか)。
    [[nodiscard]] bool IsStaleOnDisk() const;
    /// @brief ディスクから読み直す。未保存の変更は失われる。
    /// @return 読み直せたら true。
    bool ReloadFromDisk();
    /// @brief 外部の書き換え通知を畳み、静かになったら読み直す。上書き確認の保留もここで開く。毎フレーム呼ぶ。
    void ProcessDiskReload();
    /// @brief 未保存の変更があるまま外部で書き換えられたときの通知バーを描く。
    void DrawReloadBar();
    /// @brief 旧来のシーン監視。更新時刻が変わっていれば読み直す。ホットリロードが有効なときだけ呼ぶ。
    void PollSceneFileHotReload();
    /// @}

private:
    /// @brief 進行中の非同期保存。
    /// @note スレッド: result だけがワーカーとの接点。ワーカーは確定済みの値を持つ保存関数だけを実行する。他のメンバーはメインスレッドだけが読み書きし、保存完了時 (PollSave) に使う。
    /// @note 非同期保存は同時に 1 件だけ。result.valid() が true の間は新しい保存を始めない。
    struct PendingSceneSave {
        /// @note 書き込みの完了を待つ口。valid() は「起動済みで未回収」。回収は wait_for(0) で完了を確かめてから get() する (PollSave)。終了時だけ WaitForPendingSave が wait() で待つ。
        /// @note TaskSystem の future なので、破棄しても完了は待たない。待たずに破棄すると書き込みが中断されうる。
        std::future<SceneSaveResult> result; ///< シーンファイルを書き出す非同期処理の結果。
        std::string path; ///< 開始時に控えたシーンの保存先。
        std::function<void()> afterSave; ///< 保存が終わってから続ける操作。無ければ空。
        uint64_t editRevision = 0; ///< 保存した内容を採取した時点のシーン編集リビジョン。
        std::size_t undoRevision = 0; ///< 保存した内容を採取した時点の Undo 履歴のリビジョン。
        bool backup = false; ///< 中間退避用のバックアップ保存か。
    };

    [[nodiscard]] EditorContext& Ctx() const; ///< Bind 済みの Editor 状態。
    [[nodiscard]] EditorSettings& Settings() const; ///< Bind 済みの Editor 設定。
    [[nodiscard]] UndoStack& Undo() const; ///< Editor 状態が指す Undo 履歴。
    [[nodiscard]] bool IsEditMode() const; ///< Play 中でなければ true。Play の管理器が無ければ編集中とみなす。
    bool SavePrefabEditHook() const; ///< Prefab 編集の保存。フックが無ければ false。
    bool RejectSceneIOWhilePlaying(const char* action);
    /// @brief シーン保存の方法。呼び出し側は指定初期化子で名前を付けて渡す。
    struct SceneSaveOptions {
        bool backup = false;     ///< true ならバックアップ (AutoSave) として書き、本体の保存扱いにしない。
        bool background = false; ///< true なら書き込みを別スレッドで行う。
    };
    bool StartSceneSave(const std::string& path, const SceneSaveOptions& options, std::function<void()> afterSave = {});
    bool FinishSceneSave(const std::string& path, bool backup, uint64_t editRevision,
                         std::size_t undoRevision, const SceneSaveResult& result);
    void AddRecentScene(const std::string& path);
    void CacheSceneWriteTime();
    void ReportUnresolvedSceneRefs(const std::string& path) const;

    SceneDocumentHooks m_hooks; ///< Editor 状態と連動処理への呼び出し口。
    SceneDirtyTracker  m_dirtyTracker; ///< シーンの保存時点と現在の編集状態を比較する。
    uint64_t           m_sceneEditRevision = 0; ///< 非同期保存開始後に編集が加わったかを区別する番号。
    PendingSceneSave   m_pendingSceneSave; ///< 進行中のシーン保存と、完了時の編集状態照合に使うスナップショット。
    bool               m_titleInitialized = false; ///< タイトルの初回表示を済ませたか。
    bool               m_lastTitleDirty = false; ///< 最後にタイトルへ反映した未保存マークの状態。
    std::string        m_lastTitleScenePath; ///< 最後にウィンドウタイトルへ反映した編集対象とモードのキー。
    std::uint64_t      m_lastSceneWriteTime = 0; ///< 旧来のシーン監視が外部変更を見分けるための Windows 更新時刻。
    std::filesystem::file_time_type m_sceneDiskStamp{}; ///< シーンを開いたか保存した時点の更新時刻。現在の時刻と違えば外部書き込みを検知する。
    bool m_sceneDiskStampValid = false; ///< シーンファイルの照合に使える更新時刻を取得済みか。
    bool m_sceneDiskChanged = false; ///< 外部からの書き換えを検知した状態。通知バーがこれを見る。
    std::chrono::steady_clock::time_point m_sceneDiskChangedAt{}; ///< 検知した時刻。書き込み途中のファイルを開き直さないよう、少し置いてから動く。
    /// @note SaveScene は ModalDialog の onSave コールバックからも呼ばれ、そこで ModalDialog::Open* を呼ぶと実行中の std::function ごと state が壊れるため、開くのは必ずモーダル描画の外で行う。
    bool m_staleSaveConfirmPending = false; ///< 上書き確認を次フレームのモーダル外で開くための保留フラグ。
};

} // namespace fbzz::editor
