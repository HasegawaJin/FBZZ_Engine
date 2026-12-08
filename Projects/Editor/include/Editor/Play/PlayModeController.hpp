/// @file    PlayModeController.hpp
/// @brief   Separate Play ownership parks original Edit objects, runtime and Undo identities.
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
    ~PlayModeController();

    /// @brief Editor との協調相手を結ぶ。StartSession 以降の Editor 向け API はこれを済ませてから呼ぶ。
    /// @param[in] host 借用する協調相手。
    void Bind(PlayModeHost host);

    /// @brief 実行中の ProjectRuntime を返す。Play 中は Play 用、それ以外は編集用。
    /// @pre Bind 済み。
    scene::ProjectRuntime& ActiveRuntime();
    /// @brief Play ツールバーとホットキーの共通の開始経路。ガード条件をここに集める。
    /// @param[in] shadowBakePrepared 影のベイクを済ませてから呼ばれたか。
    /// @param[in] allowPhysicalInput 実機入力とウィンドウのアクティブ化を許すか。自動 Play では false。
    void StartSession(bool shadowBakePrepared = false, bool allowPhysicalInput = true);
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

    /// @note Builds and validates a separate clone before switching state; failures leave original Edit instances unchanged.
    void Play(scene::Scene& scene, const std::string& sourcePath = {}, renderer::ResourceManager* resources = nullptr);
    void Pause();
    void Stop(scene::Scene& scene);
    /// @note Safe-point disposal of Play ownership; the original Scene is never deserialized or recreated.
    bool ApplyPendingRestore(scene::Scene& scene);
    /// @note Shutdown/project switch can dispose Play ownership before unloading script modules.
    void Cancel();
    void RequestStep() {
        if (m_state == PlayState::Paused) {
            m_stepRequested = true;
        }
    }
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
    scene::Scene* ParkedEditScene() const { return m_editScene; }
    uint64_t ParkedGeneration() const { return m_parkedGeneration; }
    const std::string& Diagnostic() const { return m_diagnostic; }
    UndoStack* TemporaryUndo() const { return m_temporaryUndo.get(); }
    bool CanEditTemporaryScene(const scene::Scene* scene) const;
    void MarkTemporarySettingsChanged() { m_temporarySettingsChanged = true; }
    /// @note Tracks authoring activity; arbitrary callback field writes require explicit observation/capture.
    bool TemporarySettingsChanged() const { return m_temporarySettingsChanged; }
    void SetTemporarySettingsCleanup(std::function<void()> cleanup) { m_clearTemporarySettings = std::move(cleanup); }
    std::shared_ptr<const PlaySettingsBirthTable> AdoptionBirths() const { return m_adoptionBirths; }
    std::shared_ptr<PlayChangesAdoptionState> ChangesAdoption() const { return m_changesAdoption; }
    const std::vector<std::shared_ptr<PlaySettingsAdoptionDraft>>& AdoptionDrafts() const { return m_adoptionDrafts; }
    bool AddAdoptionDraft(std::shared_ptr<PlaySettingsAdoptionDraft> draft);
    std::shared_ptr<PlaySettingsAdoptionDraft> FindAdoptionDraft(uint64_t id) const;
    void DiscardAdoptionDraft(uint64_t id);
private:
    EditorContext& Ctx() { return *m_host.ctx; }
    scene::Scene* EditScene();
    void EnterViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels, IPanel* gameViewport);
    void BuildViewportLayout(uint32_t dockId);
    void StartStandalone(bool allowPhysicalInput);
    void LaunchStandalone(bool allowPhysicalInput);

    PlayModeHost m_host; ///< Editor との協調相手。Bind で結ぶ。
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

    PlayState m_state = PlayState::Editor;
    scene::Scene* m_editScene = nullptr;
    std::unique_ptr<scene::Scene> m_playScene;
    std::unique_ptr<scene::ProjectRuntime> m_playRuntime;
    std::unique_ptr<UndoStack> m_temporaryUndo;
    bool m_temporarySettingsChanged = false;
    std::function<void()> m_clearTemporarySettings;
    std::shared_ptr<PlaySettingsBirthTable> m_adoptionBirths;
    std::shared_ptr<PlayChangesAdoptionState> m_changesAdoption;
    std::vector<std::shared_ptr<PlaySettingsAdoptionDraft>> m_adoptionDrafts;
    uint64_t m_nextAdoptionId = 1;
    bool m_adoptionIdsExhausted = false;
    uint64_t m_parkedGeneration = 0;
    std::string m_diagnostic;
    bool m_restorePending = false;
    bool m_stepRequested = false;
};
} // namespace fbzz::editor
