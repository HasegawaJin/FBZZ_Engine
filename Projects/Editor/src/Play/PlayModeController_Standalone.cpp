/// @file    PlayModeController_Standalone.cpp
/// @brief   別プロセスで動く Standalone Play の起動前の保存確認・起動・終了監視・ログ表示を扱う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Play/StandalonePlaySession.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/UI/Widgets/ModalDialog.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>
#include <array>

namespace fbzz::editor {

void PlayModeController::StartStandalone(bool allowPhysicalInput)
{
    m_host.refreshSceneDirty();
    const bool needsSave = Ctx().sceneDirty || Ctx().currentScenePath.empty() || AssetDirtyRegistry::HasAny();
    if (needsSave) {
        // 子プロセスはディスクから開くので、シーンと相対パスのサイドカーを使用できる状態にする。
        const std::string expectedProject = m_host.projectRoot();
        const auto* expectedScene = EditScene();
        const uint64_t expectedGeneration = EditScene()->GetRenderSceneGeneration();
        const std::string expectedPath = Ctx().currentScenePath;
        ModalDialog::OpenConfirm(LOCT("Save and Start Standalone Play"),
            LOCT("Standalone Play reads the current scene and assets from disk.\n"
            "Save unsaved changes and start in a separate process?\n"
            "Cancel keeps all edits and does not start a game."),
            [this, expectedProject, expectedScene, expectedGeneration, expectedPath, allowPhysicalInput] {
                // 確認を待つ間に切り替わったプロジェクトやシーンへ、元の起動要求を適用しない。
                const bool sameScene = m_host.projectRoot() == expectedProject && EditScene() == expectedScene
                    && EditScene()->GetRenderSceneGeneration() == expectedGeneration && Ctx().currentScenePath == expectedPath;
                if (!sameScene) {
                    return;
                }
                if (m_host.standalone->IsActive() || !IsInEditor()) {
                    return;
                }

                // シーンの保存に進む前に、シーンから参照するアセットの保存を済ませる。
                if (AssetDirtyRegistry::SaveAll() != 0 || AssetDirtyRegistry::HasAny()) {
                    Toast::Error(LOCT("Standalone Play: an asset could not be saved. See Console."));
                    return;
                }
                if (Ctx().sceneDirty || Ctx().currentScenePath.empty()) {
                    m_host.saveScene(true, [this, allowPhysicalInput] { LaunchStandalone(allowPhysicalInput); });
                    return;
                }
                LaunchStandalone(allowPhysicalInput);
            });
        return;
    }
    LaunchStandalone(allowPhysicalInput);
}

void PlayModeController::LaunchStandalone(bool allowPhysicalInput)
{
    // Editor の実行状態と、子プロセスが読むビルド成果物の状態を順に確かめる。
    const bool editingScene = !m_host.standalone->IsActive() && IsInEditor() && !Ctx().InPrefabEditMode();
    if (!editingScene) {
        return;
    }
    if (Ctx().managedBuildBusy || m_host.packageBuild->IsRunning()) {
        return;
    }
    if (Ctx().sceneDirty || Ctx().currentScenePath.empty() || AssetDirtyRegistry::HasAny()) {
        Toast::Error(LOCT("Standalone Play was not started: save the current scene and assets first."));
        return;
    }
    if (m_host.isSceneStaleOnDisk()) {
        Toast::Error(LOCT("Standalone Play: the scene changed on disk. Reload or save it before starting."));
        return;
    }
    if (!m_host.saveProjectSettingsNow()) {
        Toast::Error(LOCT("Standalone Play: ProjectSettings could not be saved. See Console."));
        return;
    }

    // 現在のランチャーの場所を特定する。Sandbox から起動している場合は同じビルドの Editor を使う。
    std::array<wchar_t, 32768> executableBuffer{};
    const DWORD count = GetModuleFileNameW(nullptr, executableBuffer.data(), static_cast<DWORD>(executableBuffer.size()));
    if (!count || count == executableBuffer.size()) {
        Toast::Error(LOCT("Standalone Play could not resolve the current launcher path."));
        return;
    }
    std::filesystem::path executable(executableBuffer.data());
    if (executable.filename() != L"FBZZEditor.exe") {
        executable = executable.parent_path().parent_path() / L"Editor" / L"FBZZEditor.exe";
    }

    // セッションごとにログを分け、起動時の診断と実行時の出力を同じファイルで追う。
    static uint64_t nextSession = 0;
    const auto project = util::path_util::MakeAbsolute(util::path_util::FromUtf8(m_host.projectRoot()));
    const auto logName = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())
        + L"-" + std::to_wstring(++nextSession) + L".log";
    StandalonePlayRequest request;
    request.allowPhysicalInput = allowPhysicalInput;
    request.executable = std::move(executable);
    request.project = project;
    request.scene = util::path_util::MakeAbsolute(util::path_util::FromUtf8(Ctx().currentScenePath));
    request.log = project / L"Library" / L"StandalonePlay" / logName;
    if (!m_host.standalone->Start(request)) {
        FBZZ_LOG_ERROR("%s", m_host.standalone->Diagnostic().c_str());
        Toast::Error(m_host.standalone->Diagnostic());
        return;
    }
    FBZZ_LOG_INFO("%s", m_host.standalone->Diagnostic().c_str());
}

void PlayModeController::TickStandalone(float dt)
{
    if (!m_host.standalone->Tick(dt)) {
        return;
    }
    if (m_host.standalone->Failed()) {
        FBZZ_LOG_ERROR("%s", m_host.standalone->Diagnostic().c_str());
        Toast::Error(m_host.standalone->Diagnostic());
    } else {
        FBZZ_LOG_INFO("%s", m_host.standalone->Diagnostic().c_str());
    }
}

void PlayModeController::OpenStandaloneLog()
{
    const auto& path = m_host.standalone->LogPath();
    if (path.empty()) {
        return;
    }
    ShellExecuteW(m_host.hwnd, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}


} // namespace fbzz::editor
