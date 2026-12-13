/// @file    PlayModeController.hpp
/// @brief   Play 用の所有物を別に持ち、元の Edit 側のオブジェクト・ランタイム・Undo の同一性を退避する。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <memory>
#include <string>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>
struct HWND__;
namespace fbzz::scene {
class Scene;
class ProjectRuntime;
struct DebugViewSettings;
struct UISystemContext;
}
namespace fbzz::renderer {
class ResourceManager;
class IRenderer;
struct RenderSettings;
}
namespace fbzz::editor {
class UndoStack;
class IPanel;
struct EditorContext;
class StandalonePlaySession;
class PackageBuildService;
class MemoryLeakDiff;
class ManagedScriptEditor;
class PlaySettingsBirthTable;
class PlayChangesAdoptionState;
struct PlaySettingsAdoptionDraft;
enum class PlayState { Editor, Playing, Paused };

/// @brief PlayModeController が Play の開始・停止・復元で協調する相手。EditorApp が Init で組み立てて渡す。
/// @note 参照とポインターはすべて借用で、PlayModeController より長く生きるものだけを渡す。
struct PlayModeHost {
    EditorContext*          ctx = nullptr; ///< パネルと操作が参照する Editor 状態。Play 中は activeScene などを差し替える。
    scene::ProjectRuntime*  editRuntime = nullptr; ///< 編集シーンを駆動する ProjectRuntime。Play 中でなければこれが有効なランタイムになる。
    UndoStack*              editUndoStack = nullptr; ///< 編集側の Undo 履歴。Play 終了時にここへ戻す。
    renderer::IRenderer*    renderer = nullptr; ///< 影ベイクとスクリプトランタイムの起動に使うフレーム描画インターフェース。
    renderer::ResourceManager* resources = nullptr; ///< Play 用シーンの複製とシーン登録に使うリソース管理器。
    PackageBuildService*    packageBuild = nullptr; ///< 配布ビルド中は Play を始めないための問い合わせ先。
    StandalonePlaySession*  standalone = nullptr; ///< 別プロセスの Play セッション。
    MemoryLeakDiff*         memoryLeakDiff = nullptr; ///< Play 開始時の基準取得と、停止後の比較予約に使う。
    HWND__*                 hwnd = nullptr; ///< Standalone Play のログを開くときの親ウィンドウ。
    std::function<scene::Scene*()>           editScene; ///< 編集シーンを返す。Play 中は親に預けられた元のシーン。
    std::function<ManagedScriptEditor*()>    managedScripts; ///< C# スクリプト編集サービス。無ければ nullptr を返す。
    std::function<const std::string&()>      projectRoot; ///< 現在開いているプロジェクトのルートパス。
    std::function<bool()>                    rejectWhileSceneSaving; ///< シーン保存中なら通知して true を返す。
    std::function<void()>                    removeEditorHiding; ///< Play 用の複製で editor-only の非表示を外す。
    std::function<void()>                    refreshSceneDirty; ///< Standalone Play の前にシーンの未保存状態を最新へ更新する。
    std::function<bool(bool, std::function<void()>)> saveScene; ///< シーンを保存し、完了後に続きの処理を呼ぶ。
    std::function<bool()>                    isSceneStaleOnDisk; ///< 開いているシーンが外部から書き換えられたか。
    std::function<bool()>                    saveProjectSettingsNow; ///< ProjectSettings を今すぐ保存する。
};

class PlayModeController {
public:
    PlayModeController();
    /// @brief Play 用の所有物を解放する。
    ~PlayModeController();

    /// @brief Editor との協調相手を結ぶ。StartSession 以降の Editor 向け API はこれを済ませてから呼ぶ。
    /// @param[in] host 借用する協調相手。
    void Bind(PlayModeHost host);

    /// @brief 実行中の ProjectRuntime を返す。Play 中は Play 用、それ以外は編集用。
    /// @pre Bind 済み。
    scene::ProjectRuntime& ActiveRuntime();
    /// @brief StartSession の開始条件。
    struct SessionStartOptions {
        bool shadowBakePrepared = false; ///< 影のベイクを済ませてから呼ばれたか。
        bool allowPhysicalInput = true;  ///< 実機入力とウィンドウのアクティブ化を許すか。自動 Play では false。
    };
    /// @brief Play ツールバーとホットキーの共通の開始経路。ガード条件をここに集める。
    /// @param[in] options 開始条件。呼び出し側は指定初期化子で名前を付けて渡す。
    void StartSession(const SessionStartOptions& options);
    /// @brief Play・Standalone Play・影ベイク待ちのいずれも止める。
    void StopSession();
    /// @brief 編集中で何も待っていなければ開始し、そうでなければ停止する。
    void ToggleSession(bool allowPhysicalInput = true);
    /// @brief 影のベイク完了を待っている Play を、完了したら開始する。毎フレーム呼ぶ。
    void TickPendingShadowBake();
    /// @brief Standalone Play の終了監視を進める。
    void TickStandalone(float dt);
    /// @brief 直近の Standalone Play のログファイルを OS 既定のアプリで開く。
    void OpenStandaloneLog();
    /// @brief Script.App.Quit の要求が出ていれば Play を止める。
    void TickScriptQuit();
    /// @brief 停止予約を安全点で適用し、編集側の状態を元へ戻す。
    void FinishPendingRestore();
    /// @brief Play 中の OS カーソルの拘束・方針の適用と、Escape による解放を毎フレーム処理する。
    void UpdateCursorControls();
    /// @brief 影のベイク完了待ちか。
    bool IsShadowBakePending() const { return m_pendingShadowBakeScene != 0; }
    /// @brief 現在の Play セッションが実機入力を許すか。
    bool AllowsPhysicalInput() const { return m_allowsPhysicalInput; }
    /// @brief Script.App.Quit の保留を捨てる。終了処理やプロジェクト切り替えで呼ぶ。
    void ClearScriptQuitRequest() { m_scriptQuitSceneLifetime = 0; }
    /// @brief Play 開始時に固めた実行用の描画設定。編集側の自動保存とは独立している。
    const renderer::RenderSettings& RunRenderSettings() const { return *m_runRenderSettings; }
    /// @brief Play 開始時に固めた診断表示。
    const scene::DebugViewSettings& RunDebugView() const { return *m_runDebugView; }

    /// @brief Play 中の Game View 最大化レイアウトを、要求に合わせて出入りさせる。毎フレーム呼ぶ。
    /// @param[in] dockId 中央 DockSpace の ID。
    /// @param[in,out] panels 表示状態を一時的に書き換えるパネル一覧。
    /// @param[in] gameViewport Play 中も表示を残す Game View パネル。
    void UpdateViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels, IPanel* gameViewport);
    /// @brief Game View 最大化レイアウトから抜け、通常のレイアウトとパネル表示を戻す。
    void ExitViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels);
    /// @brief Game View 最大化レイアウトの最中か。
    bool IsViewportLayoutActive() const { return m_viewportLayoutActive; }
    /// @brief 最大化レイアウトに入る前のパネル表示状態 (並びは panels と同じ)。入っていなければ空。
    const std::vector<bool>& PanelVisibilityBeforeLayout() const { return m_layoutPanelVisibility; }

    /// @note 別の複製を作って検証してから状態を切り替える。失敗しても元の編集用インスタンスは変更しない。
    void Play(scene::Scene& scene, const std::string& sourcePath = {}, renderer::ResourceManager* resources = nullptr);
    /// @brief Play 中の更新を一時停止する。
    void Pause();
    /// @brief Play を止め、編集用のシーンへ戻す予約をする。
    /// @param[in,out] scene 編集側のシーン。
    void Stop(scene::Scene& scene);
    /// @note 安全点で Play 側の所有物を破棄する。元のシーンはデシリアライズも再作成もしない。
    bool ApplyPendingRestore(scene::Scene& scene);
    /// @note 終了やプロジェクト切り替えで、スクリプトモジュールをアンロードする前に Play 側の所有物を破棄できる。
    void Cancel();
    /// @brief 一時停止中に 1 フレーム進める要求を出す。一時停止中以外は無視する。
    void RequestStep() {
        if (m_state == PlayState::Paused) {
            m_stepRequested = true;
        }
    }
    /// @brief コマ送りの要求を 1 回だけ取り出す。
    /// @return 要求があれば true。
    bool ConsumeStep() {
        if (!m_stepRequested) {
            return false;
        }
        m_stepRequested = false;
        return true;
    }
    PlayState GetState() const { return m_state; }
    bool IsPlaying() const { return m_state == PlayState::Playing; }
    bool IsPaused() const { return m_state == PlayState::Paused; }
    bool IsInEditor() const { return m_state == PlayState::Editor; }
    bool HasPendingRestore() const { return m_restorePending; }
    scene::Scene* PlayScene() const { return m_playScene.get(); }
    scene::ProjectRuntime* PlayRuntime() const { return m_playRuntime.get(); }
    /// @brief Play の Scene View 専用の描画資源。編集時と別プロセスでの実行時は nullptr。
    scene::UISystemContext* PlaySceneUI() const { return m_playSceneUI.get(); }
    scene::Scene* ParkedEditScene() const { return m_editScene; }
    uint64_t ParkedGeneration() const { return m_parkedGeneration; }
    const std::string& Diagnostic() const { return m_diagnostic; }
    UndoStack* TemporaryUndo() const { return m_temporaryUndo.get(); }
    /// @brief 指定のシーンが Play 用の一時シーンで、編集してよいかを返す。
    /// @param[in] scene 判定するシーン。
    bool CanEditTemporaryScene(const scene::Scene* scene) const;
    void MarkTemporarySettingsChanged() { m_temporarySettingsChanged = true; }
    /// @note オーサリング操作は追跡するが、コールバックによる任意のフィールド書き込みは明示的な観測・捕捉が要る。
    bool TemporarySettingsChanged() const { return m_temporarySettingsChanged; }
    void SetTemporarySettingsCleanup(std::function<void()> cleanup) { m_clearTemporarySettings = std::move(cleanup); }
    std::shared_ptr<const PlaySettingsBirthTable> AdoptionBirths() const { return m_adoptionBirths; }
    std::shared_ptr<PlayChangesAdoptionState> ChangesAdoption() const { return m_changesAdoption; }
    const std::vector<std::shared_ptr<PlaySettingsAdoptionDraft>>& AdoptionDrafts() const { return m_adoptionDrafts; }
    /// @brief Play 中の変更を編集側へ取り込む下書きを追加する。
    /// @param[in] draft 追加する下書き。
    /// @return 追加できたら true。
    bool AddAdoptionDraft(std::shared_ptr<PlaySettingsAdoptionDraft> draft);
    /// @brief ID で取り込みの下書きを探す。
    /// @param[in] id 下書きの ID。
    /// @return 見つからなければ null。
    std::shared_ptr<PlaySettingsAdoptionDraft> FindAdoptionDraft(uint64_t id) const;
    /// @brief ID で指定した取り込みの下書きを捨てる。
    /// @param[in] id 下書きの ID。
    void DiscardAdoptionDraft(uint64_t id);
private:
    EditorContext& Ctx() { return *m_host.ctx; }
    /// @brief Play の同期取得・ストリーミング・描画資源を追跡し始める。
    void BeginPlayResources();
    /// @brief クローンの破棄後、実行前から存在した資源を残して追加分を返す。
    void EndPlayResources();
    /// @brief 編集側のシーンを返す。
    scene::Scene* EditScene();
    /// @brief Game View 最大化レイアウトへ入る。
    /// @param[in] dockId 中央 DockSpace の ID。
    /// @param[in,out] panels 表示状態を一時的に書き換えるパネル一覧。
    /// @param[in] gameViewport Play 中も表示を残す Game View パネル。
    void EnterViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels, IPanel* gameViewport);
    /// @brief Game View 最大化用の DockSpace 配置を組む。
    /// @param[in] dockId 中央 DockSpace の ID。
    void BuildViewportLayout(uint32_t dockId);
    /// @brief Standalone Play を開始する。
    /// @param[in] allowPhysicalInput 実機入力を許すか。
    void StartStandalone(bool allowPhysicalInput);
    /// @brief Standalone Play のプロセスを起動する。
    /// @param[in] allowPhysicalInput 実機入力を許すか。
    void LaunchStandalone(bool allowPhysicalInput);

    PlayModeHost m_host; ///< Editor との協調相手。Bind で結ぶ。
    bool m_trackingPlayResources = false; ///< このコントローラーが実行用資源の寿命を管理している間だけ true。
    bool m_allowsPhysicalInput = true; ///< 現在の Play セッションの実機入力を許可するか。
    bool m_inputPolicyApplied = false; ///< Play 用入力ポリシーを適用し、停止時に復元する必要があるか。
    bool m_previousPhysicalInputAllowed = true; ///< Play 開始直前の実機入力ポリシー。終了時に戻す。
    bool m_cursorApplied = false; ///< Play 開始時のカーソル初期化を済ませたか。
    bool m_cursorReleased = false; ///< Escape で一時解放したか。2 回目で Stop する。
    uint8_t m_cursorAcquireAttempts = 0; ///< Play 中のマウス取得を試行した残り回数。
    uint64_t m_pendingShadowBakeScene = 0; ///< 影のベイク完了を待っている編集シーンの世代番号。待機していなければ 0。
    bool m_pendingShadowBakeAllowPhysicalInput = true; ///< 影のベイク完了待ちのあとに開始する Play の実機入力ポリシー。
    uint64_t m_scriptQuitSceneLifetime = 0; ///< Script.App.Quit の要求を次フレームへ渡す。Scene が先に変われば捨てる。
    std::unique_ptr<renderer::RenderSettings> m_runRenderSettings; ///< Play 開始時の解決済み設定から作る実行用コピー。
    std::unique_ptr<scene::DebugViewSettings> m_runDebugView; ///< Play 開始時の診断表示。Play 中に ProjectSettings を触っても動かない。
    bool m_viewportLayoutActive = false; ///< 通常の編集レイアウトから Game View 最大化へ切り替え済みか。
    std::string m_layoutIni; ///< 最大化へ入る前の ImGui 配置。抜けるときに復元する。
    const char* m_layoutIniFilename = nullptr; ///< 最大化に入る前の ImGui 設定ファイル名。文字列は借用する。
    std::vector<bool> m_layoutPanelVisibility; ///< 最大化に入る前のパネル表示状態を並び順で控える。

    PlayState m_state = PlayState::Editor; ///< 現在の Editor / Playing / Paused の状態。
    scene::Scene* m_editScene = nullptr; ///< Play 中に退避している編集側のシーン。借用で、所有は Editor 側。
    std::unique_ptr<scene::Scene> m_playScene; ///< Play 用に複製したシーン。Play 終了で破棄する。
    std::unique_ptr<scene::ProjectRuntime> m_playRuntime; ///< Play 用シーンを動かすランタイム。
    std::unique_ptr<scene::UISystemContext> m_playSceneUI; ///< 実行中だけ使う Scene View の頂点プールとフォント。
    std::unique_ptr<UndoStack> m_temporaryUndo; ///< Play 用シーンの編集を記録する一時的な Undo 履歴。
    bool m_temporarySettingsChanged = false; ///< Play 中に一時的な設定が変更されたなら true。
    std::function<void()> m_clearTemporarySettings; ///< 一時的な設定を元へ戻す関数。
    std::shared_ptr<PlaySettingsBirthTable> m_adoptionBirths; ///< Play 設定の取り込み用に、変更の生まれを記録した表。
    std::shared_ptr<PlayChangesAdoptionState> m_changesAdoption; ///< Play 中の変更を編集側へ取り込む状態。
    std::vector<std::shared_ptr<PlaySettingsAdoptionDraft>> m_adoptionDrafts; ///< 取り込みの下書き一覧。
    uint64_t m_nextAdoptionId = 1; ///< 次に払い出す下書きの ID。
    bool m_adoptionIdsExhausted = false; ///< 下書き ID を使い切ったなら true。
    uint64_t m_parkedGeneration = 0; ///< 編集シーンを退避した時点の世代番号。
    std::string m_diagnostic; ///< 直近の失敗の診断メッセージ。なければ空。
    bool m_restorePending = false; ///< 編集シーンへ戻す処理が安全点まで保留中なら true。
    bool m_stepRequested = false; ///< コマ送りが要求されていれば true。
};
} // namespace fbzz::editor
