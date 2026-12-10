/// @file    EngineRebuildBootstrap.cpp
/// @brief   起動時 Engine 鮮度チェック + 自動リビルド・リランチ。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include <Engine/Core/Platform/EngineRebuildBootstrap.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/StringUtils.hpp>

#include <Windows.h>
#include <shellapi.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace fbzz::core {

/// @note Release (配布構成) では自己リビルド機構を持たない。
#if defined(NDEBUG)

bool CheckEngineFreshnessAndRelaunch()
{
    return false;
}

#else

namespace {

namespace fs = std::filesystem;

/// @brief ソースツリーのビルドだけが build ディレクトリ直下に置く開発用の設定ファイル名。
/// @note 生成元は Projects/Engine/CMakeLists.txt。SDK へは複製しないので、共有 SDK から起動すると見つからず何もしない。
constexpr const wchar_t* kDevConfigName = L"engine-rebuild.config";

/// @brief 読み込んだ FBZZEngine.dll のディレクトリから遡る段数。
/// @note `build/<Tree>/Binaries/<Config>/Editor/FBZZEngine.dll` から `build/<Tree>` までが 4 段。
constexpr int kDevConfigSearchDepth = 4;

constexpr const char* kBuildConfig = FBZZ_CMAKE_CONFIG; ///< Debug または Development 構成。

/// @brief engine-rebuild.config の中身。
struct DevBuildInfo
{
    fs::path buildDir;   ///< cmake --build に渡すトップ build ディレクトリ
    fs::path engineRoot; ///< engine ソースルート
    fs::path cmakeExe;   ///< configure に使われた cmake.exe
};

/// @brief module=nullptr で実行中 exe、DLL ハンドルでその DLL のフルパスを返す。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/libloaderapi/nf-libloaderapi-getmodulefilenamew GetModuleFileNameW (Return value: 切り詰め時は nSize を返す)
std::wstring GetModulePath(HMODULE module)
{
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD len = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (len == 0) {
            return {};
        }
        if (len < path.size()) {
            path.resize(len);
            return path;
        }
        path.resize(path.size() * 2);
    }
}

/// @brief dllDir とその祖先から engine-rebuild.config を探して読む。
/// @return 見つからない・必須キーが欠けているなら false。out は未定義。
bool FindDevBuildInfo(const fs::path& dllDir, DevBuildInfo& out)
{
    std::error_code ec;
    fs::path dir = dllDir;
    for (int depth = 0; depth <= kDevConfigSearchDepth && !dir.empty(); ++depth) {
        const fs::path candidate = dir / kDevConfigName;
        if (fs::is_regular_file(candidate, ec)) {
            std::ifstream in(candidate, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                const size_t eq = line.find('=');
                if (eq == std::string::npos) {
                    continue;
                }
                const std::string key = util::StringUtils::Trim(line.substr(0, eq));
                const fs::path value = util::StringUtils::ToWide(util::StringUtils::Trim(line.substr(eq + 1)));
                if (key == "build_dir") {
                    out.buildDir = value;
                } else if (key == "engine_root") {
                    out.engineRoot = value;
                } else if (key == "cmake_exe") {
                    out.cmakeExe = value;
                }
            }
            return !out.buildDir.empty() && !out.engineRoot.empty();
        }
        const fs::path parent = dir.parent_path();
        if (parent == dir) {
            break;
        }
        dir = parent;
    }
    return false;
}

/// @brief dir 以下を再帰し、ソース拡張子の最新更新時刻を返す。走査できない場合は最小値。
fs::file_time_type NewestSourceTime(const fs::path& dir)
{
    // (min) の括弧は Windows.h の min マクロによる誤展開を防ぐため。
    fs::file_time_type newest = (fs::file_time_type::min)();
    if (!fs::exists(dir)) {
        return newest;
    }

    std::error_code ec;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    while (it != end) {
        const fs::directory_entry entry = *it;

        std::error_code fileEc;
        if (entry.is_regular_file(fileEc) && !fileEc) {
            // ABI (Scene / Component レイアウト) に影響するソースのみ対象にする。
            const fs::path ext = entry.path().extension();
            if (ext == L".cpp" || ext == L".hpp" || ext == L".h" || ext == L".inl") {
                const fs::file_time_type t = fs::last_write_time(entry.path(), fileEc);
                if (!fileEc && t > newest) {
                    newest = t;
                }
            }
        }

        // increment がエラーでイテレータを進められない場合、ループが無限化しないよう打ち切る。
        it.increment(ec);
        if (ec) {
            break;
        }
    }
    return newest;
}

/// @brief バッチ用に 1 引数をダブルクオートで囲む (空白を含むパス対策の簡易版)。
std::wstring Quote(const std::wstring& s)
{
    return L"\"" + s + L"\"";
}

/// @brief 元の起動引数 (argv[1..]) を、先頭に空白を付けたクオート済みの文字列として復元する。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-commandlinetoargvw CommandLineToArgvW (戻り値は LocalFree で解放)
std::wstring RestoreRelaunchArguments()
{
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring relaunchArgs;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            relaunchArgs += L" " + Quote(argv[i]);
        }
        LocalFree(argv);
    }
    return relaunchArgs;
}

/// @brief 現在の作業ディレクトリを返す。
std::wstring CurrentDirectoryString()
{
    std::wstring cwd(MAX_PATH, L'\0');
    const DWORD cwdLen = GetCurrentDirectoryW(static_cast<DWORD>(cwd.size()), cwd.data());
    cwd.resize(cwdLen);
    return cwd;
}

/// @brief 記録された cmake が実在しなければ PATH から探す (VS 更新等でパスが変わったケース)。
std::wstring ResolveCmakePath(const DevBuildInfo& info)
{
    std::wstring cmakeW = info.cmakeExe.wstring();
    std::error_code ec;
    if (cmakeW.empty() || !fs::exists(cmakeW, ec)) {
        wchar_t found[MAX_PATH]{};
        if (SearchPathW(nullptr, L"cmake.exe", nullptr, MAX_PATH, found, nullptr) != 0) {
            cmakeW = found;
        }
    }
    return cmakeW;
}

/// @brief 一時バッチの本文に埋め込む値。
struct RebuildBatchParams {
    std::wstring pidStr;        ///< 待つ親プロセスの PID。
    std::wstring configW;       ///< ビルド構成名。
    std::wstring cmakeW;        ///< cmake.exe のパス。
    std::wstring buildDirW;     ///< ビルドディレクトリ。
    std::wstring cwd;           ///< 再起動時の作業ディレクトリ。
    std::wstring exePath;       ///< 再起動する実行ファイル。
    std::wstring relaunchArgs;  ///< 再起動時の引数 (先頭に空白付き)。
    fs::path batchPath;         ///< バッチ自身のパス (終了時に自分を削除する)。
};

/// @brief 一時バッチ本文 (cmd は UTF-8 を chcp 65001 で扱う) を組み立てる。
std::wstring BuildRebuildBatchText(const RebuildBatchParams& params)
{
    const std::wstring& pidStr = params.pidStr;
    const std::wstring& configW = params.configW;
    std::wstring bat;
    bat += L"@echo off\r\n";
    bat += L"chcp 65001 >nul\r\n";
    bat += L"rem === FBZZ Engine automatic rebuild and relaunch (generated by EngineRebuildBootstrap) ===\r\n";
    bat += L"rem 1) Wait until the parent process (PID=" + pidStr + L") releases FBZZEngine.dll\r\n";
    bat += L":waitloop\r\n";
    bat += L"tasklist /fi \"PID eq " + pidStr + L"\" /nh 2>nul | find \"" + pidStr + L"\" >nul\r\n";
    bat += L"if not errorlevel 1 (\r\n";
    bat += L"    timeout /t 1 /nobreak >nul\r\n";
    bat += L"    goto waitloop\r\n";
    bat += L")\r\n";
    bat += L"rem 2) Rebuild all targets including the Engine (incremental build)\r\n";
    bat += L"echo === Rebuilding FBZZ Engine (" + configW + L") ===\r\n";
    // --parallel 1: 並列度はルート CMakeLists.txt の /MP${FBZZ_BUILD_JOBS} に一元化しており、
    //       MSBuild のノード並列 (/m) を開くと「プロジェクト数 × /MP」の cl.exe が同時に走り、
    //       メモリ使用量が掛け算で膨らんで並行ビルドを巻き添えにする。
    bat += L"" + Quote(params.cmakeW) + L" --build " + Quote(params.buildDirW) +
           L" --config " + configW + L" --parallel 1\r\n";
    bat += L"if errorlevel 1 (\r\n";
    bat += L"    echo.\r\n";
    bat += L"    echo *** Engine rebuild FAILED - check the log above ***\r\n";
    bat += L"    pause\r\n";
    bat += L"    goto cleanup\r\n";
    bat += L")\r\n";
    bat += L"rem 3) Relaunch the app with the original working directory and arguments\r\n";
    bat += L"cd /d " + Quote(params.cwd) + L"\r\n";
    // 再起動後のプロセスで再度チェックが走り、ビルドが DLL の更新時刻をソースより
    //       後にできなかった場合に無限ループするのを防ぐ一回限りのスキップ。
    bat += L"set \"FBZZ_SKIP_ENGINE_REBUILD=1\"\r\n";
    bat += L"start \"\" " + Quote(params.exePath) + params.relaunchArgs + L"\r\n";
    bat += L":cleanup\r\n";
    // 自分自身(バッチ)を削除して終了
    bat += L"(goto) 2>nul & del " + Quote(params.batchPath.wstring()) + L"\r\n";
    return bat;
}

/// @brief バッチ本文を UTF-8 で書き出す (chcp 65001 と対応)。
bool WriteBatchFile(const fs::path& batchPath, const std::wstring& bat)
{
    std::ofstream out(batchPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        FBZZ_LOG_WARN("EngineRebuild: failed to create the temporary batch file: %s",
                      util::StringUtils::ToNarrow(batchPath.wstring()).c_str());
        return false;
    }
    const std::string utf8 = util::StringUtils::ToNarrow(bat);
    out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    return true;
}

/// @brief 新しいコンソールでバッチを起動する (timeout / echo / pause 用に独立コンソールが要る)。
bool LaunchBatchInNewConsole(const fs::path& batchPath)
{
    std::wstring command = L"cmd.exe /c " + Quote(batchPath.wstring());
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                   CREATE_NEW_CONSOLE, nullptr, nullptr, &si, &pi);
    if (!ok) {
        FBZZ_LOG_WARN("EngineRebuild: failed to launch the rebuild batch file (err=%lu)", GetLastError());
        return false;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

/// @brief 「親プロセス終了を待つ → cmake ビルド → 再起動」を行う一時バッチを生成し起動する。
/// @note 実行中プロセスは `FBZZEngine.dll` をロックしているため自プロセスではビルドできず、
///       バッチへ委譲して本体終了・DLL 解放後にビルドさせる。
bool SpawnRebuildAndRelaunch(const std::wstring& exePath, const DevBuildInfo& info)
{
    RebuildBatchParams params;
    params.exePath = exePath;
    params.relaunchArgs = RestoreRelaunchArguments();
    params.cwd = CurrentDirectoryString();
    params.pidStr = std::to_wstring(GetCurrentProcessId());
    params.buildDirW = info.buildDir.wstring();
    params.configW = util::StringUtils::ToWide(kBuildConfig);
    params.cmakeW = ResolveCmakePath(info);

    // 一時バッチのパス (PID でユニーク化)
    std::wstring tempDir(MAX_PATH, L'\0');
    const DWORD tempLen = GetTempPathW(static_cast<DWORD>(tempDir.size()), tempDir.data());
    tempDir.resize(tempLen);
    params.batchPath = fs::path(tempDir) / (L"fbzz_engine_rebuild_" + params.pidStr + L".bat");

    if (!WriteBatchFile(params.batchPath, BuildRebuildBatchText(params))) {
        return false;
    }
    return LaunchBatchInNewConsole(params.batchPath);
}

} // namespace

bool CheckEngineFreshnessAndRelaunch()
{
    // 再起動直後の一回はスキップ (無限ループ防止)
    if (GetEnvironmentVariableW(L"FBZZ_SKIP_ENGINE_REBUILD", nullptr, 0) != 0) {
        return false;
    }

    const std::wstring exePath = GetModulePath(nullptr);
    if (exePath.empty()) {
        return false;
    }

    // 実際にロード済みの `FBZZEngine.dll` のパスを取得する。exe 隣のコピーと
    //       `Binaries/<Config>/` 直下のどちらを読んでいても、そこから build ディレクトリを遡れる。
    const HMODULE engineDll = GetModuleHandleW(L"FBZZEngine.dll");
    if (!engineDll) {
        return false;
    }
    const std::wstring dllPathStr = GetModulePath(engineDll);
    if (dllPathStr.empty()) {
        return false;
    }
    const fs::path dllPath = dllPathStr;

    // 共有 SDK・配布物には engine-rebuild.config が無い → 何もしない。
    DevBuildInfo info;
    if (!FindDevBuildInfo(dllPath.parent_path(), info)) {
        return false;
    }

    std::error_code ec;
    if (!fs::exists(info.buildDir, ec) || !fs::exists(info.engineRoot, ec)) {
        return false;
    }

    const fs::file_time_type dllTime = fs::last_write_time(dllPath, ec);
    if (ec) {
        return false;
    }

    // ABI に効く 3 ライブラリのソース最新時刻を求める。
    fs::file_time_type newest = (fs::file_time_type::min)();
    for (const wchar_t* sub : { L"Projects/Math", L"Projects/Physics", L"Projects/Engine" }) {
        const fs::file_time_type t = NewestSourceTime(info.engineRoot / sub);
        if (t > newest) {
            newest = t;
        }
    }

    // ソースが DLL より新しくなければ最新 → 続行。
    if (newest <= dllTime) {
        return false;
    }

    FBZZ_LOG_INFO("EngineRebuild: the Engine sources are newer than FBZZEngine.dll, so a rebuild is proposed");

    const int choice = MessageBoxW(
        nullptr,
        L"The Engine sources are newer than the current build.\n"
        L"Rebuild now and restart the app?\n\n"
        L"[Yes]  Exit -> rebuild the Engine with cmake -> restart automatically\n"
        L"[No]   Keep running the current build",
        L"FBZZ Engine - Confirm Rebuild",
        MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND);
    if (choice != IDYES) {
        return false;
    }

    return SpawnRebuildAndRelaunch(exePath, info);
}

#endif // NDEBUG

} // namespace fbzz::core
