/// @file    EditorApp.hpp
/// @brief   エディター全体のライフサイクルを管理する。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <Editor/Panels/Workspace/StatusBar.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Op/HotkeyManager.hpp>
#include <Editor/Diagnostics/Logging/ConsoleSink.hpp>
#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Editor/Project/ProjectSession.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Play/StandalonePlaySession.hpp>
#include <Editor/Playtest/InputRecorder.hpp>
#include <Editor/Playtest/PlaytestRunner.hpp>
#include <Engine/Core/Platform/IModule.hpp>
#include <Engine/Rendering/DebugCamera.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshSurfaceComponent.hpp>
#include <Engine/Project/ProjectRuntime.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct HWND__;
struct ImPlotContext;
namespace fbzz::renderer {
class IImGuiRenderer;
class IRenderer;
class ResourceManager;
class SurfacePatchSelectionCacheOwner;
}
namespace fbzz::scene { struct RenderFrameGeometryCache; }
namespace fbzz::core     { class Window; }
namespace fbzz::editor::ai {
class EditorBusDispatcher;
class NamedPipeServer;
}

namespace fbzz::editor {

struct ProfilerViewState;
class ProfilerHistoryStore;
struct FlipbookInspectorState;
namespace fluideditor { struct FluidExtrasState; }
namespace animpreview { struct AnimationPreviewContext; }

class ViewportPanel;
class BuildOutputPanel;
class HotkeyEditorPanel;
class ProjectSettingsPanel;
class BuildSettingsPanel;
class AssetBrowserPanel;
class ConsolePanel;
class ProfilerPanel;
class RenderPassViewerPanel;
class MapEditorPanel;
class IblBakePanel;
class VolumeFlipbookBakePanel;
class FluidEditorPanel;
class AssetAuditPanel;
class AssetMaintenancePanel;
class NavigationPanel;
class AiSettingsPanel;
class ManagedScriptEditor;
class SequenceMoviePanel;
class ShaderHotReloadService;
class ProjectSettingsAutoSave;
class SceneAutoSaveService;
class PrefabEditSession;
class SceneDocumentService;
/// @note TerrainTool.hpp は imgui に依存するため前方宣言のみに留め、unique_ptr で所有して隠蔽する (EditorApp.hpp を imgui 非依存に保つ)。
class TerrainTool;

class EditorApp final : public core::IModule {
public:
    EditorApp();
    ~EditorApp(); ///< TerrainTool の完全型が見えるところ (EditorApp.cpp) で定義する

    /// @param[in] enableViewports false の場合は Scene / Game の描画と撮影を省く。
    /// @return 初期化済みなら false。
    bool Init(renderer::IRenderer& renderer, renderer::IImGuiRenderer& imguiRenderer,
              renderer::ResourceManager& resources, core::Window& window, bool enableViewports = true);
    /// @brief Editor が持つパネル・サービス・GPU リソースを解放する。
    void Shutdown();

    /// @brief `--batch` 起動の設定。シナリオを回し終えたら Application を終了させる。
    struct BatchOptions {
        std::filesystem::path   scenarioPath; ///< Playtest シナリオ (*.playtest.json) のパス。空ならバッチ起動ではない。
        std::filesystem::path   reportPath; ///< 結果レポートの出力先パス。
        playtest::PlaytestOptions playtest; ///< Playtest の実行オプション。
        [[nodiscard]] bool IsEnabled() const { return !scenarioPath.empty(); }
    };
    /// @pre ProjectSession::Open の後、Application::Run の前に呼ぶ。
    void ConfigureBatch(BatchOptions options) { m_batch = std::move(options); }
    /// @return 0 = 全合格 / 1 = 不合格 / 2 = シナリオを読めない・開始できない。バッチでなければ 0。
    [[nodiscard]] int BatchExitCode() const { return m_batchExitCode; }
    /// @brief Editor の描画ループで保存済みの映像設定を 1 回実行して終了する。
    bool ConfigureMovieExport(const std::filesystem::path& settings);

    /// @brief IModule — app::Run() から呼ばれるライフサイクル
    [[nodiscard]] bool OnInit()               override;
    void               OnInputPolled()        override;
    /// @param[in] dt 前フレームからの経過時間 [秒]。
    void               OnUpdate(float dt)     override;
    /// @param[in] dt 前フレームからの経過時間 [秒]。
    void               OnLateUpdate(float dt) override;
    /// @brief 1 フレーム分のシーン描画 (Scene / Game ビュー) を行う。
    void               OnRender()             override;
    /// @brief IModule の終了処理。Shutdown と同じ後始末を行う。
    void               OnShutdown()           override;

    /// @brief フレーム先頭で Undo の記録先と Viewport の RT サイズを確定し、ImGui フレームを始める。
    void BeginFrame();
    /// @brief 登録済みの全パネルとメニュー・通知を ImGui へ描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void RenderPanels(EditorContext& ctx);
    /// @brief ImGui の描画データを確定して書き出す。
    /// @param[in] imguiRenderer 描画データの出力先。
    void EndFrame(renderer::IImGuiRenderer& imguiRenderer);

    EditorContext& GetContext() { return m_ctx; }
    /// @brief プロジェクトの開閉を行うサービス。起動側は Init の後、Application::Run の前に Open を呼ぶ。
    ProjectSession& GetProjectSession() { return *m_project; }
    /// @brief Editor Playの更新・描画・ScriptRuntimeが参照する唯一のSceneManagerを返す。
    /// @note Application 側の SceneManager と混在すると、LoadScene 要求を受けた Manager が Update されず Game Viewport だけシーン遷移しない。
    scene::SceneManager& GetSceneManager() { return m_playMode.ActiveRuntime().GetSceneManager(); }

private:
    /// @name IModule ループが所有するステート

    struct FocusAnim {
        bool          active   = false; ///< true の間、カメラを target へ向けて補間している。
        math::Vector3 startPos = {}; ///< 補間開始時のカメラ位置 (ワールド空間)。
        math::Vector3 endPos   = {}; ///< 補間終了時のカメラ位置 (ワールド空間)。
        math::Vector3 target   = {}; ///< 注視するワールド座標。
        float         t        = 0.0f; ///< 補間の経過時間 [秒]。
    };

    /// @brief メインループ前に 1 回描画して、shader / PSO などを先行生成する。
    void WarmupRenderResources();
    /// @brief カメラの射影切り替え・テレポート・選択へのフォーカス補間を進める。
    /// @param[in] dt 前フレームからの経過時間 [秒]。
    void UpdateFocusAnim(float dt);
    void RenderSceneView(const renderer::Camera& gameCamera, fbzz::LayerMask gameCullingMask,
                         scene::RenderFrameGeometryCache* frameGeometry);
    void RenderGameView(const renderer::Camera& gameCamera, fbzz::LayerMask gameCullingMask,
                        const std::string& cameraId,
                        scene::RenderFrameGeometryCache* frameGeometry);

    std::unique_ptr<scene::Scene>  m_scene; ///< Editor 側が保持するシーン。
    scene::ProjectRuntime          m_runtime; ///< プロジェクトのランタイム状態。
    renderer::DebugCamera          m_debugCamera; ///< Scene ビューで使う編集用カメラ。
    scene::UISystemContext         m_sceneUICtx; ///< Scene ビューの UI システム文脈。
    FocusAnim                      m_focusAnim; ///< 選択へのフォーカス補間の状態。
    float                          m_simulationDt = 0.0f; ///< 今フレームのシミュレーション刻み [秒]。コマ送りでは 1/60。

    /// @brief メインメニューバーを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void BuildMenuBar(EditorContext& ctx);
    /// @brief Play / Pause / Step のツールバーを描く。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void BuildPlayToolbar(EditorContext& ctx);
    /// @brief Help > About。メニューの中で Begin すると閉じた瞬間に消えるので、毎フレーム別に描く。
    void DrawAboutDialog();
    bool m_aboutRequested = false; ///< true なら次の描画で About ダイアログを開く。
    /// @brief ビルド失敗時に、ツールバー下へ消えない通知バーを描画する (Show / Dismiss)。
    void DrawBuildNotificationBar(EditorContext& ctx);
    /// @brief GUID 重複を抱えているとき、同じ場所へ通知バーを描画する。
    /// @note 重複はスキャン中の Console エラーでしか報告されず、起動ログに流れて誰も気づかないまま参照が吸われ続けていたため画面にも出す。
    void DrawGuidConflictBar(EditorContext& ctx);
    /// @brief Map 編集モードの切替要求を処理する。Play 中は強制的にモードを抜ける。
    /// @param[in] dockId レイアウトを組み直すドッキング領域の ID。
    void ProcessMapEditingModeTransition(uint32_t dockId);
    /// @brief Map 編集モードへ入り、専用レイアウトに切り替える。
    /// @param[in] dockId レイアウトを組み直すドッキング領域の ID。
    void EnterMapEditingMode(uint32_t dockId);
    /// @brief Map 編集モードを抜けて通常のレイアウトへ戻す。
    /// @param[in] dockId レイアウトを組み直すドッキング領域の ID。
    void ExitMapEditingMode(uint32_t dockId);
    /// @brief Map 編集モード用のドッキングレイアウトを組む。
    /// @param[in] dockId レイアウトを組み直すドッキング領域の ID。
    void BuildMapEditingLayout(uint32_t dockId);
    /// @brief 既定のショートカットを HotkeyManager へ登録する。
    void RegisterDefaultHotkeys();


    /// @name Operator モデル (Docs/design/editor-operator-model.md)

    /// @brief メニュー・ホットキー・コマンドパレットは、いずれもここへ登録された操作の
    /// @brief 投影として描かれる。実行可能条件 (poll) を 1 箇所に持つことで、
    /// @brief 「メニューではグレーアウトなのにホットキーからは通る」を構造的に防ぐ。
    void RegisterBuiltinOperators();
    /// @brief Workspace (レイアウト・モード切替) 系の operator を登録する。
    void RegisterWorkspaceOperators();
    /// @brief 設定ロードと直接APIのライブ反映を共有する。
    void ApplyEditorSettingsToContext(bool loadPanels);
    /// @brief パネル表示 / UI スケール / Prefab 編集モードの操作 (src/Op/PanelOperators.cpp)。
    /// @brief m_panels を参照するため EditorApp のメンバー関数として登録する。
    void RegisterPanelOperators();
    /// @brief ウィンドウ名または View メニュー名 (大小無視の完全一致) でパネルを引く。
    [[nodiscard]] IPanel* FindPanelByName(const std::string& name) const;

    /// @brief パネル側の設定を回収して editor_settings.toml へ即時書き出す。
    /// @note ビルド構成のように落ちても残ってほしい設定があるため Shutdown とは別に呼べる。Shutdown はこれに加えカメラ等も回収する。
    void PersistEditorSettings();
    /// @brief EditorContext のライブ値を m_settings へ書き戻す。Shutdown と PersistEditorSettings が共有する。
    void CaptureEditorSettingsFromContext();

    /// @brief 通常 Workspace でのパネル開閉状態を EditorSettings へ採る / 戻す。
    /// @note Map Mode と Play Maximized は visible を一時潰すため、そのまま保存すると「パネルが 1 枚しか無い」状態が焼き付く。
    void CaptureNormalPanelVisibility();
    /// @brief CaptureNormalPanelVisibility で採った通常 Workspace のパネル開閉状態へ戻す。
    void RestorePanelVisibility();
    /// @brief panel.focus を「既に手元にあるパネルポインタ」から呼ぶ小さな包み。panel が null なら何もしない。
    /// @note メニュー側は具体ポインタを持つが名前引きへ戻さず operator を通す (人と AI の経路を揃えるため)。
    void InvokePanelFocus(IPanel* panel);
    /// @brief 1 つの operator をメニュー項目として描く。
    /// @brief 表示名・実行可否・ショートカット表示をすべてレジストリと HotkeyManager から引く。
    /// @brief labelOverride は文脈で名前が変わる項目 (Prefab 編集中の "Save Prefab") 用。
    bool MenuItemOp(const char* operatorId, const char* labelOverride = nullptr);
    /// @brief 引数付きで呼ぶメニュー項目。ラジオ表示 (View Mode の 4 つ) と、
    /// @brief 対象を指定するトグル (パネルの表示切替) がこれを使う。
    /// @brief チェックマークは operator の checked を同じ args で評価した値になる。
    bool MenuItemOpArgs(const char* operatorId, const OpArgs& args,
                        const char* labelOverride = nullptr);
    /// @brief 4 面が共有する実行文脈を組み立てる (生成箇所を 1 つに保つ)。
    [[nodiscard]] OpContext MakeOpContext();
    [[nodiscard]] bool      CanInvokeOperator(std::string_view id, const OpArgs& args = {});
    [[nodiscard]] OpResult  InvokeOperator(std::string_view id, const OpArgs& args = {});
    /// @brief メニューやツールバーから操作を実行する。失敗したら理由を通知に出す。
    /// @see Editor/UI/OperatorFeedback.hpp
    OpResult                RunOperator(std::string_view id, const OpArgs& args = {});
    /// @brief Viewport パネルのサイズが変わっていれば、描画先の RT を作り直す。
    void ResizeViewportRTsIfNeeded();
    /// @brief シェーダーのコンパイルを進め、有効ならシーンファイルの更新も監視する。
    void CheckHotReload();

    /// @brief コマンドパレット (Ctrl+K): アクション/アセット/GameObject を横断検索して実行する。
    void RefreshPaletteAssetIndex();
    /// @brief コマンドパレットを描き、選んだ項目を実行する。
    /// @param[in,out] ctx パネルと操作が共有する Editor 状態。
    void DrawCommandPalette(EditorContext& ctx);

    /// @brief ディスク上で書き換わったアセットを、実行中のキャッシュへ読み直す。
    void ProcessAssetDiskReloads();


    /// @brief ショートカット一覧オーバーレイ (F1) と選択ヒストリ (Alt+←/→)。
    void DrawShortcutsOverlay(EditorContext& ctx);
    /// @brief 現在の選択を選択ヒストリへ追加する。
    void RecordSelectionHistory();
    /// @brief 選択ヒストリを前後へたどり、選択を移す。
    /// @param[in] dir 負なら過去へ、正なら未来へ進む向き。
    void NavigateSelectionHistory(int dir);

    /// @brief AI Command Bus の所有権と寿命は EditorApp に集約し、Panel には制御コールバックだけを公開する。
    bool StartAiCommandBus();
    /// @brief AI Command Bus を停止して関連リソースを解放する。
    void StopAiCommandBus();
    /// @brief AI 要求 1 行を処理する。
    std::string HandleAiRequest(const std::string& request);

    EditorContext                        m_ctx; ///< パネルと操作が参照する現在の Editor 状態。
    std::unique_ptr<ImPlotContext, void (*)(ImPlotContext*)> m_implotContext; ///< 起動時に所有するプロット用 UI コンテキスト。初期化の途中で終了しても解放する。
    std::vector<std::unique_ptr<IPanel>> m_panels; ///< 毎フレーム更新・描画する Editor パネルの所有コンテナ。
    SequenceMoviePanel* m_sequenceMoviePanel = nullptr; ///< 映像出力の記録と読み戻しを描画フレーム境界で進めるパネル。
    bool m_movieExportBatch = false; ///< 保存済み映像設定で起動し、完了時に Editor を閉じるか。
    std::unique_ptr<StatusBar>           m_statusBar; ///< Editor ウィンドウ下部の操作と状態表示を担当する、所有するバー。

    UndoStack          m_undoStack; ///< 現在の編集操作を取り消し・再適用するための履歴。
    std::shared_ptr<FlipbookInspectorState> m_flipbookInspector; ///< Flipbook Inspector の UI 状態。
    std::shared_ptr<fluideditor::FluidExtrasState> m_fluidExtras; ///< Fluid Editor 補助 UI の状態束。
    std::shared_ptr<ProfilerHistoryStore> m_profilerHistory; ///< Profiler 履歴と benchmark 採取。
    std::shared_ptr<ProfilerViewState> m_profilerView; ///< Profiler / Memory 診断表示の UI 状態。
    std::shared_ptr<animpreview::AnimationPreviewContext> m_animationPreview; ///< Animation Preview のセッション状態。m_ctx.animationPreview が参照する。
    HotkeyManager      m_hotkeys; ///< 編集中のパネルやモードに応じてショートカットを解決する。
    HotkeyEditorPanel* m_hotkeyEditorPanel = nullptr; ///< ショートカット設定の表示を制御するパネル。実体は m_panels が所有する。
    OperatorRegistry   m_operators; ///< メニュー、キー、パレット、AI バスから共通で呼ぶ編集操作の登録簿。
    ConsoleSink        m_consoleSink; ///< パネルから参照できるログを受け取る出力先。
    EditorSettings     m_settings; ///< パネル配置やカメラなど Editor 固有の永続設定。
    PackageBuildService m_packageBuild; ///< 配布ビルドの実行と結果を管理するサービス。
    PlayModeController              m_playMode; ///< 編集シーンとエディター内 Play シーンの切り替えと寿命を管理する。
    StandalonePlaySession           m_standalonePlay; ///< 別プロセスで動く Standalone Play の起動・終了・ログを管理する。
    MemoryLeakDiff     m_memoryLeakDiff; ///< Play 開始時に取った Renderer リソースの基準。Stop 後の復元が落ち着いてから比べる。
    std::unique_ptr<FluidBakeService> m_fluidBake; ///< パネルが閉じている間も続行する流体ベイクとプレビューの窓口。m_ctx.fluidBake が参照する。
    std::unique_ptr<TerrainTool>    m_terrainTool; ///< pimpl: EditorApp.hpp が imgui に依存しないよう unique_ptr で隠蔽
    std::string                     m_normalLayoutIni; ///< Play 用のレイアウトに切り替える前の通常レイアウト。
    const char*                     m_normalIniFilename = nullptr; ///< Play へ切り替える前の ImGui 設定ファイル名。文字列は借用する。
    std::vector<bool>               m_normalPanelVisibility; ///< Play に切り替える前の m_panels の表示状態を並び順で控える。
    bool                            m_terrainToolWasActive = false; ///< Map Editor を出るときに Terrain Tool を戻すための作動状態の控え。
    int                             m_terrainToolModeBeforeMap = 0; ///< Map Editor へ移る前に Terrain Tool で選択していたモード。

    /// @note m_ctx.buildConsole がこれを指し、Build Output パネル・StatusBar・通知バーが共有する。
    BuildConsole             m_buildConsole; ///< 各種コンパイルの出力、診断、結果をパネルへ配る。
    BuildOutputPanel*        m_buildOutputPanel = nullptr; ///< ビルド結果の表示を制御するパネル。実体は m_panels が所有する。

    std::unique_ptr<ai::EditorBusDispatcher> m_aiDispatcher; ///< AI バスの要求を現在のシーンと操作登録簿へ振り分ける。
    std::unique_ptr<ai::NamedPipeServer>      m_aiPipeServer; ///< AI バスとの名前付きパイプ接続を所有する。

    std::unique_ptr<ai::EditorBusDispatcher> m_playtestDispatcher; ///< Playtest の手順が叩く専用のバス。AI のパイプを閉じていても (バッチ実行でも) 回せるよう別に持つ。
    playtest::PlaytestRunner                 m_playtest; ///< 現在の Playtest シナリオと各手順の進行状態。
    playtest::InputRecorder                  m_inputRecorder; ///< Playtest に再利用する入力イベントの記録器。
    BatchOptions                             m_batch; ///< コマンドラインから指定したシナリオと出力設定。
    bool                                     m_batchStarted = false; ///< バッチシナリオの開始処理を済ませたか。
    int                                      m_batchExitCode = 0; ///< バッチ終了時にランチャーへ返す終了コード。
    /// @brief シナリオを 1 フレーム進める。OnInputPolled から呼ぶ。
    void TickPlaytest();

    std::unique_ptr<ShaderHotReloadService> m_shaderHotReload; ///< HLSL ソースの変更検知と差分コンパイル、シェーダーの再読み込みを進めるサービス。


    /// @brief ディスク変更を検知したアセットの、最後に通知が来た時刻。
    /// @note 1 回の保存で通知は複数回届き途中状態を掴むこともあるため、静かになるまで待って 1 回だけ読み直す。
    std::unordered_map<std::string, std::chrono::steady_clock::time_point>
                 m_pendingAssetReloadAt; ///< アセットパスごとの、最後にディスク変更通知が来た時刻。


    std::unique_ptr<ProjectSettingsAutoSave> m_projectSettingsAutoSave; ///< ProjectSettings.toml の変化検出と自動保存。
    std::unique_ptr<SceneAutoSaveService> m_sceneAutoSave; ///< 編集シーンの定期退避、セッションの生存印、クラッシュ復旧の提案。

    /// @brief コマンドパレット (Ctrl+K) の状態。
    std::vector<std::string> m_paletteAssetPaths;      ///< 開いた瞬間のアセット索引スナップショット
    bool                     m_commandPaletteOpen = false;   ///< 起動要求フラグ
    char                     m_commandPaletteQuery[256] = {}; ///< 検索クエリ入力バッファ
    int                      m_commandPaletteSel = 0;        ///< 選択中の候補行
    bool                     m_commandPaletteFocus = false;  ///< 開いた次フレームで検索欄へフォーカス

    std::unique_ptr<SceneDocumentService> m_sceneDocument; ///< 編集シーンの新規・開く・保存・未保存追跡・ディスク上の書き換えへの追従・ウィンドウタイトル。
    std::unique_ptr<ProjectSession> m_project; ///< プロジェクトの開閉と、C# 管理スクリプト・ImGui レイアウトの寿命。
    std::unique_ptr<PrefabEditSession> m_prefabEdit; ///< Prefab 編集モードの出入り・保存・ディスク変更の反映。

    bool                         m_showShortcutsOverlay = false; ///< ショートカット一覧オーバーレイ (F1) と選択ヒストリ (Alt+←/→)。
    std::vector<scene::EntityID> m_selectionHistory;          ///< 選択の往復履歴
    int                          m_selectionHistoryIndex = -1; ///< 選択の往復履歴 m_selectionHistory の現在位置。履歴が空なら -1。
    bool                         m_selectionNavigating = false; ///< 履歴移動由来の選択は再記録しない
    scene::EntityID              m_lastRecordedSelection;       ///< 直近で履歴に積んだ選択 (既定=INVALID)

    HWND__*                                  m_hwnd          = nullptr; ///< 起動元ウィンドウの借用 Win32 ハンドル。
    core::Window*                            m_window        = nullptr; ///< ウィンドウの表示や復旧状態を参照する借用ウィンドウ。
    renderer::IRenderer*                     m_renderer      = nullptr; ///< 起動元が所有するフレーム描画インターフェース。
    renderer::IImGuiRenderer*                m_imguiRenderer = nullptr; ///< 起動元が所有する ImGui 描画インターフェース。
    renderer::ResourceManager*               m_resources     = nullptr; ///< 起動元が所有する描画・アセット用リソース管理器。
    std::shared_ptr<renderer::SurfacePatchSelectionCacheOwner> m_surfacePatchPlans; ///< Pure bounded Scene/Game Water plans; RenderSystem pins the owner across recording callbacks.
    ViewportPanel*                           m_sceneViewportPanel     = nullptr; ///< Scene ビューのパネル。実体は m_panels が所有する。
    ViewportPanel*                           m_gameViewportPanel      = nullptr; ///< Game ビューのパネル。実体は m_panels が所有する。
    ViewportPanel*                           m_uiViewportPanel        = nullptr; ///< UI ビューのパネル。実体は m_panels が所有する。
    ProjectSettingsPanel*                    m_projectSettingsPanel   = nullptr; ///< Project Settings パネル。実体は m_panels が所有する。
    BuildSettingsPanel*                      m_buildSettingsPanel     = nullptr; ///< Build Settings パネル。実体は m_panels が所有する。
    AssetBrowserPanel*                       m_assetBrowserPanel      = nullptr; ///< 1 枚目の Asset Browser (ファイル監視とインポートを担当する枚)。
    std::vector<AssetBrowserPanel*>          m_assetBrowserPanels; ///< 開いている Asset Browser 全部。ルートの差し替えのように全枚に配る操作で使う。
    ConsolePanel*                            m_consolePanel           = nullptr; ///< StatusBar から Asset Browser と同じ操作感で開閉するため、専用ポインタで保持する。
    ProfilerPanel*                           m_profilerPanel          = nullptr; ///< Profiler パネル。実体は m_panels が所有する。
    RenderPassViewerPanel*                   m_renderPassViewerPanel  = nullptr; ///< Render Pass Viewer パネル。実体は m_panels が所有する。
    MapEditorPanel*                          m_mapEditorPanel         = nullptr; ///< Map Editor パネル。実体は m_panels が所有する。
    IblBakePanel*                            m_iblBakePanel           = nullptr; ///< IBL Bake パネル。実体は m_panels が所有する。
    VolumeFlipbookBakePanel*                 m_volumeFlipbookBakePanel = nullptr; ///< Volume Flipbook Bake パネル。実体は m_panels が所有する。
    FluidEditorPanel*                        m_fluidEditorPanel       = nullptr; ///< Fluid Editor パネル。実体は m_panels が所有する。
    AssetAuditPanel*                         m_assetAuditPanel        = nullptr; ///< Asset Audit パネル。実体は m_panels が所有する。
    AssetMaintenancePanel*                   m_assetMaintenancePanel  = nullptr; ///< Asset Maintenance パネル。実体は m_panels が所有する。
    size_t m_dismissedGuidConflicts = 0; ///< 通知バーを閉じたときの件数。これより増えたらもう一度出す。
    bool   m_guidConflictBarDismissed = false; ///< GUID 重複の通知バーを閉じていれば true。
    NavigationPanel*                         m_navigationPanel        = nullptr; ///< Navigation パネル。実体は m_panels が所有する。
    AiSettingsPanel*                         m_aiSettingsPanel        = nullptr; ///< AI Settings パネル。実体は m_panels が所有する。
    bool m_viewportsEnabled = true; ///< Scene View と Game View の生成・描画を有効にするか。
    renderer::ResourceHandle<renderer::RenderTargetTag> m_sceneViewportRT; ///< Scene View の描画先をリソース管理器で解決するためのハンドル。
    renderer::ResourceHandle<renderer::RenderTargetTag> m_gameViewportRT; ///< Game View の描画先をリソース管理器で解決するためのハンドル。
    /// @brief このフレームで RT を作り直したか。OnRender の «出ているビューだけ描く» 判定へ渡す。
    /// @note 作り直した直後の RT は中身が未定義 (DX12 は解放待ち領域を使い回すため «少し前の絵» が残る)。描画を省いたフレームでパネルがそれを貼ると絵が重なって出る。
    bool m_sceneViewportRTRecreated = false; ///< このフレーム中に Scene View の描画先を再作成したか。
    bool m_gameViewportRTRecreated  = false; ///< このフレーム中に Game View の描画先を再作成したか。

};

} // namespace fbzz::editor
