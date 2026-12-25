/// @file    PlayModeController_Session.cpp
/// @brief   Editor 内 Play の開始・停止・影ベイク待ち・復元を、Editor の状態と協調させて進める。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Play/StandalonePlaySession.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Editor/Diagnostics/Rendering/SpatialDebugOverlay.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Script/Managed/ManagedScriptEditor.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/PlayAssetLoadScope.hpp>
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Asset/Streaming/StreamedTextureResolver.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Project/ProjectRuntime.hpp>
#include <Engine/Project/RuntimeWarmup.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptValidation.hpp>
#include <Engine/Scene/Systems/Lighting/DirectionalShadowBakeSystem.hpp>
#include <Graphics/Features/Geometry/MaterialPipelineCache.hpp>
#include <Graphics/Features/Geometry/TransientDrawBuffers.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <utility>

namespace fbzz::editor {

void PlayModeController::BeginPlayResources()
{
    // 前のフレームで描画スレッドが追加した分も、編集側の貸出本数に含める。
    m_host.renderer->WaitForCpuFrame();
    m_host.renderer->ExecuteResourceOperation([this] {
        renderer::BeginTransientDrawBuffers(*m_host.resources);
        renderer::BeginTransientMaterialPipelines(*m_host.resources);
        m_host.resources->Shaders().BeginTransientScene();
    });
    asset::StreamedTextureResolver::Engine().BeginTransientSession();
    m_trackingPlayResources = true;
}

void PlayModeController::EndPlayResources()
{
    if (!m_trackingPlayResources) {
        return;
    }
    m_trackingPlayResources = false;
    m_host.renderer->ExecuteResourceOperation([this] {
        renderer::EndTransientDrawBuffers(*m_host.resources);
        renderer::EndTransientMaterialPipelines(*m_host.resources);
        m_host.resources->Shaders().EndTransientScene();
    });
    // OnDestroy までに取得した同期固定を先に外し、利用中の資産をストリーマーに判定させる。
    asset::PlayAssetLoadScope::ReleasePlayAssets();
    asset::StreamedTextureResolver::Engine().EndTransientSession();
    // 次の実行で同じアドレスが別モデルに再利用されても、前の骨アニメーションの計算結果を引かない。
    asset::AssetManager::BumpAssetGeneration();
}

void PlayModeController::StartSession(const SessionStartOptions& options)
{
    const bool shadowBakePrepared = options.shadowBakePrepared;
    const bool allowPhysicalInput = options.allowPhysicalInput;
    if (m_host.rejectWhileSceneSaving()) {
        return;
    }
    if (m_host.packageBuild->IsRunning() || m_pendingShadowBakeScene) {
        return;
    }
    // Play ツールバーボタンと Ctrl+P ホットキーの共通経路。
    // ガード条件をここに集約し、どの入力経路でも同じ前提チェックを通す。
    if (!Ctx().activeScene || !IsInEditor() || m_host.standalone->IsActive()) {
        return;
    }
    if (Ctx().managedBuildBusy) {
        // 自動実行から来た開始の要求は、断っても画面には何も出ない。理由をログに残す。
        FBZZ_LOG_WARN("Play: not started because C# scripts are being built or checked");
        return;
    }
    // Prefab 編集面には「シーン」が無い (カメラもライトも無い、プレファブ単体)。
    // そのまま Play すると空舞台で動き出し、Stop 時の復元も Prefab 内容に対して行われるため、
    // 編集面から出るまで開始させない。
    if (Ctx().InPrefabEditMode()) {
        FBZZ_LOG_WARN("Play: close the prefab edit mode first");
        return;
    }

    m_allowsPhysicalInput = allowPhysicalInput;
    if (Ctx().playExecutionMode == PlayExecutionMode::STANDALONE) {
        StartStandalone(allowPhysicalInput);
        return;
    }

    if (!shadowBakePrepared) {
        const auto cacheDir = util::path_util::FromUtf8(Ctx().projectRoot) / "Library" / "DirectionalShadowBake";
        const auto status = scene::RequestDirectionalShadowBake(*EditScene(), cacheDir, Time::frameCount);
        if (status == scene::DirectionalShadowBakeStatus::PENDING) {
            m_pendingShadowBakeScene = EditScene()->GetRenderSceneGeneration();
            m_pendingShadowBakeAllowPhysicalInput = allowPhysicalInput;
            Toast::Info(LOCT("Preparing baked shadows before Play"));
            return;
        }
        if (status == scene::DirectionalShadowBakeStatus::UNAVAILABLE) {
            Toast::Warning(LOCT("Shadow bake unavailable. Play will use realtime shadows."));
        }
    }

    // 一覧と同じ検証を行う。Awake による設定を許すため、開始可否はランタイムで再判定する。
    OpArgs requirementArgs;
    requirementArgs.Set("showPanel", false);
    (void)editor::InvokeOperator(Ctx(), "script.requirements.validate", requirementArgs);
    const auto& requirementReview = Ctx().scriptRequirementReview;
    if (!requirementReview.rows.empty()) {
        for (const auto& row : requirementReview.rows)
            FBZZ_LOG_ERROR("Script requirement: %s",
                           scene::FormatScriptRequirementIssue(row.issue).c_str());
        Toast::Error(std::to_string(requirementReview.rows.size()) +
                     " required setting issue(s) — Script Requirements / Console");
    }

    std::vector<std::string> selected;
    for (const auto id : Ctx().selectedEntities) if (auto* object = EditScene()->GetGameObject(id)) selected.push_back(object->instanceId);
    // クローンのコールバックより前に適用する。自動起動が、ホストのカーソルを一瞬でも捕まえないようにする。
    m_previousPhysicalInputAllowed = core::Cursor::IsPhysicalInputAllowed();
    m_inputPolicyApplied = true;
    core::Cursor::SetPhysicalInputAllowed(allowPhysicalInput);
    Ctx().requests.Cancel<request::FocusGameViewport>();
    Ctx().requests.Cancel<request::CaptureGameCursor>();
    // 複製時の同期ロードと非同期要求も追跡する。検証で起動を中止した場合はここで返す。
    BeginPlayResources();
    {
        const asset::PlayAssetLoadScope playAssets;
        Play(*EditScene(), Ctx().currentScenePath, m_host.resources);
    }
    if (!IsPlaying()) {
        EndPlayResources();
        core::Cursor::SetPhysicalInputAllowed(m_previousPhysicalInputAllowed);
        m_inputPolicyApplied = false;
        // 通知は数秒で消える。自動実行でも後から理由を調べられるように、ログにも残す。
        FBZZ_LOG_ERROR("Play did not start: %s", Diagnostic().c_str());
        Toast::Error(Diagnostic());
        return;
    }
    if (auto* managedScripts = m_host.managedScripts()) {
        managedScripts->BeginPlaySession();
    }
    Ctx().activeScene = PlayScene();
    Ctx().runtime = PlayRuntime();
    Ctx().undoStack = TemporaryUndo();
    std::vector<scene::EntityID> restored;
    for (const auto& guid : selected) if (auto* object = Ctx().activeScene->FindByGuid(guid)) restored.push_back(object->GetID());
    RestoreEntitySelection(Ctx(), std::move(restored));
    // Editor 専用の表示状態をクローン側へ戻す。元の作成中のオブジェクトには触れない。
    m_host.removeEditorHiding();
    const asset::PlayAssetLoadScope runtimeAssets;
    auto& runtime = ActiveRuntime();
    runtime.ApplySettings(Ctx().projectSettings);
    m_playSceneUI = std::make_unique<scene::UISystemContext>();
    runtime.ApplyAdditionalUIContext(Ctx().projectSettings, *m_playSceneUI);
    runtime.GetSceneManager().SetAudioManager(core::Application::Get().GetAudioManager());
    const auto projectRoot = util::path_util::FromUtf8(Ctx().projectRoot);
    runtime.RegisterScenes(projectRoot, *m_host.resources);
    // ゲームの途中で初めて使う素材の読み込みで画面が止まらないように、開始の待ち時間のうちに済ませる。
    scene::WarmRuntimeAssets(*m_host.resources, projectRoot / scene::RUNTIME_WARMUP_FILE);
    core::Cursor::ClearRequests();
    Ctx().projectSettings.cursor.Apply(Ctx().projectRoot);
    runtime.ActivateScriptRuntime(core::Application::Get().GetRenderer(),
        static_cast<uint32_t>(Ctx().gameViewportWidth), static_cast<uint32_t>(Ctx().gameViewportHeight));
    m_scriptQuitSceneLifetime = 0;
    ActiveRuntime().SetScriptQuitHandler([](void* context, uint64_t lifetime) {
        static_cast<PlayModeController*>(context)->m_scriptQuitSceneLifetime = lifetime;
    }, this);
    // 実行中の品質変更は専用コピーへ限定し、アセットと編集側の自動保存を汚さない。
    (void)asset::ResolveRenderPipelineSettings(Ctx().projectSettings.render,
        Ctx().projectSettings.renderPipelineAssetPath, *m_runRenderSettings);
    *m_runDebugView = Ctx().projectSettings.debugView;
    core::Application::Get().SetActiveRenderSettings(m_runRenderSettings.get());
    // Play 中の増加も Stop 後の残りも、この 1 つの基準から測る。
    if (Ctx().resources != nullptr) {
        m_host.memoryLeakDiff->CaptureBaseline(*Ctx().resources, "Play");
        // 最初の Play だけ «セッション基準» も置く。キャッシュの初回充填と、
        // 往復のたびに積むリークを、1 往復ぶんの差分だけでは区別できないため。
        m_host.memoryLeakDiff->CaptureSessionBaselineIfAbsent(*Ctx().resources);
    }
    if (IsPlaying() && allowPhysicalInput && Ctx().playFocusMode != EditorContext::PlayFocusMode::Unfocused) {
        Ctx().requests.Post(request::FocusGameViewport{});
    }
}

void PlayModeController::TickPendingShadowBake()
{
    if (!m_pendingShadowBakeScene) {
        return;
    }
    if (!EditScene() || EditScene()->GetRenderSceneGeneration() != m_pendingShadowBakeScene) {
        FBZZ_LOG_WARN("Play: the scene changed while its shadows were being baked, so Play did not start");
        m_pendingShadowBakeScene = 0;
        return;
    }
    if (!IsInEditor() || Ctx().InPrefabEditMode()) {
        scene::CancelDirectionalShadowBake(*EditScene());
        m_pendingShadowBakeScene = 0;
        return;
    }
    if (m_host.packageBuild->IsRunning() || Ctx().managedBuildBusy) {
        return;
    }

    renderer::RenderSettings settings;
    (void)asset::ResolveRenderPipelineSettings(Ctx().projectSettings.render,
        Ctx().projectSettings.renderPipelineAssetPath, settings);
    settings.StripDebugVisualization();
    scene::ProcessDirectionalShadowBake(*EditScene(), *m_host.renderer, *m_host.resources, settings, Time::frameCount);
    const auto status = scene::GetDirectionalShadowBakeStatus(*EditScene());
    if (status == scene::DirectionalShadowBakeStatus::PENDING) {
        return;
    }

    m_pendingShadowBakeScene = 0;
    if (status == scene::DirectionalShadowBakeStatus::UNAVAILABLE) {
        Toast::Warning(LOCT("Shadow bake unavailable. Play will use realtime shadows."));
    }
    StartSession({.shadowBakePrepared = true, .allowPhysicalInput = m_pendingShadowBakeAllowPhysicalInput});
}

void PlayModeController::StopSession()
{
    if (m_pendingShadowBakeScene) {
        if (EditScene() && EditScene()->GetRenderSceneGeneration() == m_pendingShadowBakeScene) {
            scene::CancelDirectionalShadowBake(*EditScene());
        }
        m_pendingShadowBakeScene = 0;
        return;
    }
    ResetSpatialDebugCapture();
    if (m_host.standalone->IsActive()) {
        m_host.standalone->Stop();
        return;
    }
    m_scriptQuitSceneLifetime = 0;
    if (!Ctx().activeScene || IsInEditor()) {
        return;
    }
    // 実行用コピーを切り離す。ProjectSettings は Play 中も編集側の正本を保持する。
    core::Application::Get().SetActiveRenderSettings(nullptr);
    // AudioSystemはSimOnlyのため、EditModeへ戻った後ではループVoiceを停止できない。
    // PauseではなくPlay終了時だけ一括停止し、BGMがEditor操作中まで残ることを防ぐ。
    if (auto* audioManager = core::Application::Get().GetAudioManager()) {
        audioManager->StopAllVoices();
    }
    Stop(*Ctx().activeScene);
}

void PlayModeController::ToggleSession(bool allowPhysicalInput)
{
    if (IsInEditor() && !m_host.standalone->IsActive() && !m_pendingShadowBakeScene) {
        StartSession({.allowPhysicalInput = allowPhysicalInput});
    } else {
        StopSession();
    }
}

void PlayModeController::Bind(PlayModeHost host)
{
    m_host = std::move(host);
}

scene::ProjectRuntime& PlayModeController::ActiveRuntime()
{
    return PlayRuntime() ? *PlayRuntime() : *m_host.editRuntime;
}

scene::Scene* PlayModeController::EditScene()
{
    return m_host.editScene();
}

void PlayModeController::TickScriptQuit()
{
    if (!m_scriptQuitSceneLifetime) {
        return;
    }

    // 要求は 1 回だけ消費する。要求を出した Scene が既に入れ替わっていれば捨てる。
    const uint64_t requested = std::exchange(m_scriptQuitSceneLifetime, uint64_t{0});
    scene::Scene* active = ActiveRuntime().GetActiveScene();
    if (active && active->GetRenderSceneGeneration() == requested && !IsInEditor()) {
        StopSession();
    }
}

void PlayModeController::FinishPendingRestore()
{
    if (!HasPendingRestore()) {
        return;
    }

    // 停止で選択が消えないよう、編集側へ戻す前に GUID で控える。
    Ctx().undoStack = m_host.editUndoStack;
    std::vector<std::string> selected;
    if (Ctx().activeScene) {
        for (const auto id : Ctx().selectedEntities) {
            if (const auto* object = Ctx().activeScene->GetGameObject(id)) {
                selected.push_back(object->instanceId);
            }
        }
    }
    if (!ApplyPendingRestore(*EditScene())) {
        return;
    }

    m_scriptQuitSceneLifetime = 0;
    if (auto* managedScripts = m_host.managedScripts()) {
        managedScripts->EndPlaySession();
    }
    Ctx().activeScene = EditScene();
    Ctx().editScene = EditScene();
    Ctx().runtime = m_host.editRuntime;
    m_host.editUndoStack->SetRecordingEnabled(true);
    m_host.editRuntime->ActivateScriptRuntime(*m_host.renderer, static_cast<uint32_t>(Ctx().gameViewportWidth), static_cast<uint32_t>(Ctx().gameViewportHeight));
    std::vector<scene::EntityID> restored;
    for (const auto& guid : selected) {
        if (auto* object = EditScene()->FindByGuid(guid)) {
            restored.push_back(object->GetID());
        }
    }
    RestoreEntitySelection(Ctx(), std::move(restored));
    Ctx().playSceneName.clear();
    m_host.memoryLeakDiff->ScheduleCompare(3, "Play -> Stop");
}

} // namespace fbzz::editor
