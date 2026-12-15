/// @file    StandaloneEntry.cpp
/// @brief   Standalone の起動、ログとランタイム寿命を Engine 内へ閉じる。
/// @author  Hasegawa Jin
/// @date    2026-10-30
#include <Engine/Standalone.hpp>
#include <Engine/Asset/Registry/AssetSession.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Diagnostics/CrashHandler.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Logger/ILogSink.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Project/ProjectResolver.hpp>
#include <Engine/Project/ProjectSettings.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Project/StandaloneProjectModule.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/PackageUserData.hpp>
#include <Core/Util/PathUtil.hpp>
#include <toml++/toml.hpp>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <shellapi.h>

#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

namespace fbzz {
namespace {

namespace dir_util = fbzz::util::dir_util;
namespace file_io = fbzz::util::file_io;
namespace path_util = fbzz::util::path_util;

/// @brief 起動対象のプロジェクトパスを決める。
/// @note Editor の Tools > Standalone が渡す --project は自動検出より優先する。
std::filesystem::path ParseProjectPath()
{
    std::filesystem::path projectPath;

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        // Editor は --standalone も渡してくるが、この exe は常に Standalone なので読み捨てる。
        for (int i = 1; i < argc; ++i) {
            if (std::wstring(argv[i]) == L"--project" && i + 1 < argc) {
                projectPath = argv[++i];
            }
        }
        LocalFree(argv);
    }

    if (!projectPath.empty()) {
        return projectPath;
    }
    return ProjectResolver::FindStandaloneRoot(dir_util::GetExecutableDirectory());
}

/// @brief 構造化配布だけでプロジェクト固有のユーザー領域を初期化する。
/// @param[in] project 解決済みの起動対象。
/// @return 従来配置では何も変更せず true。構造化配布の ID や保存先が不正なら false。
bool PreparePackageUserData(const LaunchProject& project)
{
    const auto package = util::package_layout::StructuredRootFromBinary(dir_util::GetExecutableDirectory());
    if (package.empty()) {
        return true;
    }

    // 別プロジェクトを明示した実行では配布ゲームの進行を共有しない。
    std::error_code error;
    if (!std::filesystem::equivalent(project.root, util::package_layout::Content(package), error)) {
        return !error;
    }
    std::string text;
    if (!file_io::ReadText(project.projectFile, text)) {
        return false;
    }
    const auto parsed = toml::parse(text);
    if (!parsed) {
        return false;
    }
    const auto id = parsed.table()["project"]["project_id"].value_or(std::string{});
    return util::package_user_data::Initialize(package, id);
}

/// @brief ゲームログを起動時に決めた game.log に書き出すシンク。
/// @note WIN32 サブシステムはコンソールがなく printf が見えない。OutputDebugString もデバッガなしでは確認できないため、ファイルに残す。
struct FileLogSink final : fbzz::core::ILogSink {
    std::ofstream file; ///< ログの書き出し先。

    void OnLog(const fbzz::core::LogEntry& entry) override
    {
        if (!file.is_open()) {
            return;
        }
        const char* prefix = "";
        switch (entry.level) {
        case fbzz::core::LogLevel::DEBUG:
            prefix = "[DEBUG] ";
            break;
        case fbzz::core::LogLevel::INFO:
            prefix = "[INFO]  ";
            break;
        case fbzz::core::LogLevel::WARNING:
            prefix = "[WARN]  ";
            break;
        case fbzz::core::LogLevel::LOG_ERROR:
            prefix = "[ERROR] ";
            break;
        }
        file << prefix << entry.message << '\n';
        file.flush();
    }
};

void OpenGameLog(FileLogSink& sink, const char* applicationName)
{
    const auto& profile = util::package_user_data::Root();
    const auto directory = profile.empty() ? dir_util::GetExecutableDirectory() : profile / L"Logs";
    sink.file = file_io::OpenBinaryWriter(directory / L"game.log");
    if (!sink.file.is_open()) {
        return;
    }

    const std::time_t now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char timeBuf[64] = {};
    ctime_s(timeBuf, sizeof(timeBuf), &now);
    sink.file << "=== " << applicationName << " Log === " << timeBuf;
    fbzz::core::Logger::AddSink(&sink);
}

/// @brief ProjectSettings からウィンドウ設定を構築して StandaloneProjectModule を起動する。
/// @note Application::Init() 前にウィンドウサイズを決定し、Renderer 初期化時点で正しいバックバッファを作る。
[[nodiscard]] int RunStandalone(fbzz::core::Application& app, const fbzz::LaunchProject& project)
{
    fbzz::ProjectSettings settings;
    if (!settings.Load(path_util::ToUtf8(project.settingsFile))) {
        MessageBoxW(nullptr, L"Failed to load ProjectSettings.", L"FBZZ Runtime", MB_OK | MB_ICONERROR);
        return 1;
    }

    // ProjectSettings の renderer 指定 (dx11/dx12) でレンダラーを生成する (--renderer= があれば Application::Init 内でそちらが優先)。
    if (!app.Init(fbzz::scene::MakeWindowConfig(settings, project.root), settings.app.rendererBackend)) {
        return 1;
    }

    auto& renderer = app.GetRenderer();
    fbzz::renderer::ResourceManager resources(renderer);
    app.SetResourceManager(&resources);
    fbzz::asset::AssetSession assets(resources, path_util::ToUtf8(asset::ProjectAssetsDirPath(project.root)) + "/");

    fbzz::scene::StandaloneProjectModule module(
        renderer, resources, project.root, project.sceneFile, settings);
    return app.Run(module) && module.StartedSuccessfully() ? 0 : 1;
}

} // namespace

int RunStandaloneApplication(const char* applicationName)
{
    if (!applicationName) {
        return 1;
    }
    const std::filesystem::path projectPath = ParseProjectPath();
    if (projectPath.empty()) {
        MessageBoxW(nullptr,
                    L"Project path was not specified and the project was not found.\n\ngame.exe --project <path>",
                    L"FBZZ Runtime", MB_OK | MB_ICONERROR);
        return 1;
    }

    fbzz::ProjectResolver resolver;
    if (!resolver.Resolve(projectPath)) {
        MessageBoxW(nullptr, resolver.ErrorMessage().c_str(), L"FBZZ Runtime", MB_OK | MB_ICONERROR);
        return 1;
    }
    const fbzz::LaunchProject& project = resolver.Get();

    // Assets と Library/Baked は常に .fbzz_proj 基準。Structured では Data/Content がここに当たる。
    const std::filesystem::path& workingDirectory = project.root;
    if (!SetCurrentDirectoryW(workingDirectory.c_str())) {
        MessageBoxW(nullptr, L"Could not enter the project directory.", L"FBZZ Runtime", MB_OK | MB_ICONERROR);
        return 1;
    }

    // ワーカーがキャッシュを参照し始める前に書き込み先を一度だけ確定する。
    if (!PreparePackageUserData(project)) {
        MessageBoxW(nullptr, L"Could not prepare local game data. Check project_id and LOCALAPPDATA.",
                    L"FBZZ Runtime", MB_OK | MB_ICONERROR);
        return 1;
    }
    FileLogSink logSink;
    OpenGameLog(logSink, applicationName);

    // 終了処理でのクラッシュも、次回の通知と同じ Saved/Crashes で扱う。
    const auto& profile = util::package_user_data::Root();
    const auto& crashRoot = profile.empty() ? workingDirectory : profile;
    fbzz::core::CrashHandler::Install(crashRoot, applicationName);
    fbzz::core::CrashHandler::NotifyUnreported(crashRoot, applicationName, true);
    fbzz::core::DeveloperMode::InitFromCommandLine();


    auto& app = fbzz::core::Application::Get();
    const int result = RunStandalone(app, project);

    app.Shutdown();
    fbzz::core::Logger::RemoveSink(&logSink);
    return result;
}

} // namespace fbzz
