/// @file    StandaloneMain.cpp
/// @brief   配布用 Sandbox のプロジェクト起動。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#include "LaunchArgs.hpp"
#include <Engine/Asset/Registry/AssetSession.hpp>
#include <Engine/Project/ProjectResolver.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Project/StandaloneProjectModule.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Diagnostics/CrashHandler.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Core/Platform/EngineRebuildBootstrap.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <Windows.h>

#include <cstdint>
#include <filesystem>

namespace fbzz::sandbox {
namespace {

using fbzz::util::StringUtils;
namespace dir_util = fbzz::util::dir_util;

/// @brief プロジェクトをゲームとして起動する。
/// @param[in,out] app ウィンドウと描画を初期化し、ゲームループを実行するアプリケーション。
/// @param[in] project プロジェクトのルート、設定、開始シーンのパス。
/// @return ゲームループ終了で 0、設定の読み込みやアプリケーションの初期化に失敗した場合は 1。
[[nodiscard]] int RunStandalone(core::Application& app, const LaunchProject& project)
{
    // ウィンドウとレンダラーを作る前にプロジェクトの起動設定を読み込む。
    ProjectSettings settings;
    if (!settings.Load(StringUtils::PathToUtf8(project.settingsFile))) {
        MessageBoxW(nullptr, L"Failed to load ProjectSettings.", L"FBZZ Sandbox", MB_OK | MB_ICONERROR);
        return 1;
    }

    // Application::Init は明示された --renderer= をプロジェクトの設定より優先する。
    if (!app.Init(scene::MakeWindowConfig(settings, project.root), settings.app.rendererBackend)) {
        return 1;
    }

    // ゲームループの間、プロジェクトのアセットを参照できるようにする。
    auto& renderer = app.GetRenderer();
    renderer::ResourceManager resources(renderer);
    app.SetResourceManager(&resources);
    asset::AssetSession assets(resources, StringUtils::PathToUtf8(project.root / L"Assets") + "/");

    scene::StandaloneProjectModule module(
        renderer, resources, project.root, project.sceneFile, settings);
    return app.Run(module) && module.StartedSuccessfully() ? 0 : 1;
}

} // namespace

/// @brief コマンドラインからプロジェクトを決めて Sandbox を実行する。
/// @see Docs/design/crash-report.md
int Run()
{
    // 開発ビルドで DLL の再ビルドが必要なら、ファイルのロックを解くために終了する。
    if (fbzz::core::CheckEngineFreshnessAndRelaunch()) {
        return 0;
    }

    // 起動設定からプロジェクトを確定し、見つからなかった理由を表示する。
    const LaunchArgs args = LaunchArgs::Parse();

    if (args.projectPath.empty()) {
        MessageBoxW(nullptr,
                    L"Project path was not specified and the Sandbox default project was not found.\n\nSandboxStandalone.exe --project <path>",
                    L"FBZZ Sandbox", MB_OK | MB_ICONERROR);
        return 1;
    }

    ProjectResolver resolver;
    if (!resolver.Resolve(args.projectPath)) {
        MessageBoxW(nullptr, resolver.ErrorMessage().c_str(), L"FBZZ Sandbox", MB_OK | MB_ICONERROR);
        return 1;
    }
    const LaunchProject& project = resolver.Get();

    // 作業ディレクトリを実行ファイルの隣へ移し、クラッシュレポートはプロジェクトのルートに置く。
    SetCurrentDirectoryW(dir_util::GetExecutableDirectory().wstring().c_str());

    const std::string crashAppName = StringUtils::PathToUtf8(project.root.filename());
    core::CrashHandler::Install(project.root, crashAppName);
    core::CrashHandler::NotifyUnreported(project.root, crashAppName, true);
    core::DeveloperMode::InitFromCommandLine();

    // 起動モードに対応したループを実行し、終了時にアプリケーションを解放する。
    auto& app = core::Application::Get();
    const int result = RunStandalone(app, project);

    app.Shutdown();
    return result;
}

} // namespace fbzz::sandbox

int main()
{
    return fbzz::sandbox::Run();
}
