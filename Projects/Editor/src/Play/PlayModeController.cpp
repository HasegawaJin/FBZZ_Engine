/// @file    PlayModeController.cpp
/// @brief   検証済みの Play 用クローンは、元の Edit のインスタンスと、その物理・ランタイムの所有を壊さない。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/Play/PlaySettingsBirthTable.hpp>
#include <Editor/Play/PlaySettingsAdoption.hpp>
#include <Editor/Play/PlayChangesAdoption.hpp>
#include <Engine/Asset/PlayAssetLoadScope.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Project/ProjectRuntime.hpp>
#include <Engine/Scene/ControlPoints/ControlPointAdapters.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Input/Input.hpp>
#include <Engine/Input/InputActionMap.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>
#include <algorithm>
#include <chrono>
#include <limits>
#include <thread>
namespace fbzz::editor {
namespace {
constexpr std::chrono::milliseconds COLLECTION_RETRY_STEP{50}; ///< 前の Play のスクリプトの片付けを待つ長さ。試し直すたびに、この長さずつ延ばす。
constexpr int MAX_COLLECTION_RETRIES = 10; ///< 試し直す回数の上限。ホスト側が片付けを頼める回数と同じ。

/// @brief 編集側の世代から Play 用の世代を作る。前の Play のスクリプトの片付け待ちなら、短く待って試し直す。
/// @param[in,out] managed スクリプトのランタイム。
/// @param[in] generation 保持した編集側の世代 ID。
/// @return 作れたら true。失敗の理由は managed の診断に残る。
/// @note 開始と停止を続けて繰り返すと片付け待ちになる。ここで断ると、Play を押しても始まらないように見える。
bool ForkGenerationForPlay(scene::ManagedScriptRuntime& managed, uint64_t generation)
{
    int retries = 0;
    while (!managed.ForkRetainedGenerationForPlay(generation)) {
        if (!managed.IsCollectionPending() || retries == MAX_COLLECTION_RETRIES) {
            return false;
        }
        ++retries;
        std::this_thread::sleep_for(COLLECTION_RETRY_STEP * retries);
    }
    if (retries > 0) {
        FBZZ_LOG_INFO("Play: waited for the scripts of earlier sessions to be released (retries=%d)", retries);
    }
    return true;
}
} // namespace

PlayModeController::PlayModeController()
    : m_runRenderSettings(std::make_unique<renderer::RenderSettings>())
    , m_runDebugView(std::make_unique<scene::DebugViewSettings>())
{
}
PlayModeController::~PlayModeController()
{
    Cancel();
    m_adoptionDrafts.clear();
}
void PlayModeController::Play(scene::Scene& scene, const std::string& sourcePath, renderer::ResourceManager* resources)
{
    if (m_state != PlayState::Editor || m_restorePending) {
        return;
    }
    m_diagnostic.clear();
    if (scene.IsExecutionParked()) {
        m_diagnostic = "Edit Scene is already parked by another Play session.";
        return;
    }
    scene::FlushWorldTransforms(scene);
    if (!scene::ValidateStaticControlPointBakes(scene)) {
        m_diagnostic = "The static bake of the control points is stale or invalid. Update the bake before running Play.";
        return;
    }
    auto createClone = scene::SceneSerializer::PreparePlayClone(scene, resources, sourcePath, m_diagnostic);
    if (!createClone) {
        FBZZ_LOG_ERROR("Play clone capture failed: %s", m_diagnostic.c_str());
        return;
    }
    struct ParkGuard {
        scene::Scene& scene; ///< 実行を止めて退避しているシーン。
        bool transferred = false; ///< 所有権を別へ渡し終えたか。true なら破棄時に実行停止を解除しない。
        /// @brief 所有権を渡していなければ、シーンの実行停止を解除する。
        ~ParkGuard() {
            if (!transferred) {
                scene.SetExecutionParked(false);
            }
        }
    } park{scene};
    scene.SetExecutionParked(true);
    auto& managed = scene::ManagedScriptRuntime::Instance();
    const uint64_t generation = managed.IsLoaded() ? managed.RetainAppliedGeneration() : 0;
    if (managed.IsLoaded() && !generation) {
        m_diagnostic = managed.LastDiagnostic();
        return;
    }
    const auto rollbackGeneration = [&managed, generation] {
        if (!generation) {
            return;
        }
        (void)managed.ActivateRetainedGeneration(generation);
        managed.ReleaseRetainedGeneration(generation);
    };
    if (generation && !ForkGenerationForPlay(managed, generation)) {
        m_diagnostic = managed.LastDiagnostic();
        rollbackGeneration();
        return;
    }
    auto clone = createClone();
    if (!clone) {
        rollbackGeneration();
        m_diagnostic = "Play clone construction failed; Edit objects are unchanged.";
        return;
    }
    scene::FlushWorldTransforms(*clone);
    if (!scene::ValidateStaticControlPointBakes(*clone)) {
        clone.reset();
        rollbackGeneration();
        m_diagnostic = "Could not validate the control-point bake of the Play Scene.";
        return;
    }
    // シリアライズのコールバックは、切り離したクローンでだけ動かす。退避した Edit のインスタンスでは動かさない。
    if (!scene::SceneSerializer::ValidatePlayClone(*clone, m_diagnostic)) {
        clone.reset();
        rollbackGeneration();
        FBZZ_LOG_ERROR("Play clone validation failed: %s", m_diagnostic.c_str());
        return;
    }
    std::shared_ptr<PlaySettingsBirthTable> births;
    if (generation) {
        births = std::make_shared<PlaySettingsBirthTable>();
        if (!births->Capture(scene, *clone, m_diagnostic)) {
            clone.reset();
            rollbackGeneration();
            return;
        }
    }
    auto changes = PlayChangesAdoptionState::Begin(scene, *clone, m_diagnostic);
    if (!changes) {
        clone.reset();
        rollbackGeneration();
        return;
    }
    m_changesAdoption = std::move(changes);
    m_adoptionBirths = std::move(births);
    m_editScene = &scene;
    m_playScene = std::move(clone);
    park.transferred = true;
    m_playRuntime = std::make_unique<scene::ProjectRuntime>();
    m_playRuntime->BindExternalScene(m_playScene.get());
    m_temporaryUndo = std::make_unique<UndoStack>();
    m_temporarySettingsChanged = false;
    m_parkedGeneration = generation;
    m_state = PlayState::Playing;
    scene::ScriptProfiler::SetExecutionMode(true);
    input::Input::Reset();
    input::InputActionMap::SetEnabled(true);
}
void PlayModeController::Pause()
{
    if (m_state == PlayState::Playing) {
        m_state = PlayState::Paused;
    } else if (m_state == PlayState::Paused) {
        m_state = PlayState::Playing;
    }
}
bool PlayModeController::AddAdoptionDraft(std::shared_ptr<PlaySettingsAdoptionDraft> draft)
{
    if (!draft || m_adoptionIdsExhausted || m_adoptionDrafts.size() >= 256) {
        return false;
    }
    draft->id = m_nextAdoptionId;
    if (m_nextAdoptionId == std::numeric_limits<uint64_t>::max()) {
        m_adoptionIdsExhausted = true;
    } else {
        ++m_nextAdoptionId;
    }
    m_adoptionDrafts.push_back(std::move(draft));
    return true;
}
std::shared_ptr<PlaySettingsAdoptionDraft> PlayModeController::FindAdoptionDraft(uint64_t id) const
{
    const auto found = std::find_if(m_adoptionDrafts.begin(), m_adoptionDrafts.end(), [id](const auto& draft) { return draft->id == id; });
    return found == m_adoptionDrafts.end() ? nullptr : *found;
}
void PlayModeController::DiscardAdoptionDraft(uint64_t id)
{
    std::erase_if(m_adoptionDrafts, [id](const auto& draft) { return draft->id == id; });
}
bool PlayModeController::CanEditTemporaryScene(const scene::Scene* scene) const
{
    return m_state != PlayState::Editor && !m_restorePending && m_playRuntime &&
        m_playRuntime->GetActiveScene() == scene && m_temporaryUndo && m_temporaryUndo->IsRecordingEnabled();
}
void PlayModeController::Stop(scene::Scene& scene)
{
    (void)scene;
    if (m_state == PlayState::Editor) {
        return;
    }
    core::Cursor::ResetForEditor();
    input::InputActionMap::SetEnabled(false);
    m_restorePending = true;
}
bool PlayModeController::ApplyPendingRestore(scene::Scene& scene)
{
    if (!m_restorePending) {
        return false;
    }
    if (&scene != m_editScene) {
        m_diagnostic = "Stop target must be the parked original Edit Scene.";
        return false;
    }
    if (m_changesAdoption) {
        m_changesAdoption->Finish(true);
    }
    Cancel();
    return true;
}
void PlayModeController::Cancel()
{
    if (m_state == PlayState::Editor && !m_playScene && !m_playRuntime && !m_parkedGeneration && !m_restorePending) {
        return;
    }
    if (m_changesAdoption) {
        m_changesAdoption->Finish(false);
    }
    // コマンドは正確な Play のインスタンスと世代トークンを保持する。コールバックとクローンの破棄の前に、すべてのコマンドを解放する。
    m_temporaryUndo.reset();
    m_temporarySettingsChanged = false;
    if (m_clearTemporarySettings) {
        m_clearTemporarySettings();
    }
    m_clearTemporarySettings = {};
    // Stop、プロジェクト切替、ウィンドウを閉じた場合に共通。前の描画入力を読み終えてから返す。
    if (m_trackingPlayResources) {
        m_host.renderer->WaitForCpuFrame();
    }
    {
        const asset::PlayAssetLoadScope playAssets(m_trackingPlayResources);
        if (m_playRuntime) {
            m_playRuntime->Shutdown();
        }
        m_playScene.reset();
        m_playRuntime.reset();
        m_playSceneUI.reset();
    }
    EndPlayResources();
    if (m_editScene) {
        m_editScene->SetExecutionParked(false);
    }
    m_state = PlayState::Editor;
    m_restorePending = false;
    m_stepRequested = false;
    m_editScene = nullptr;
    auto& managed = scene::ManagedScriptRuntime::Instance();
    if (m_parkedGeneration) {
        if (!managed.ActivateRetainedGeneration(m_parkedGeneration)) {
            m_diagnostic = "Original Edit objects restored; managed catalog activation failed: " + managed.LastDiagnostic();
            FBZZ_LOG_ERROR("%s", m_diagnostic.c_str());
        }
        managed.ReleaseRetainedGeneration(m_parkedGeneration);
        m_parkedGeneration = 0;
    }
    scene::ScriptProfiler::SetExecutionMode(false);
    input::Input::Reset();
    core::Cursor::ResetForEditor();
}
} // namespace fbzz::editor
