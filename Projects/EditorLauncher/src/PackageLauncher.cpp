/// @file    PackageLauncher.cpp
/// @brief   配布フォルダの位置を基準にゲーム本体を起動し、終了コードを呼び出し元へ返す。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <filesystem>
#include <string>
#include <system_error>

namespace fbzz::package_launcher {
namespace {

/// @brief コンソールのない配布版でも障害箇所を確認できるようにする。
/// @param[in] message 失敗した処理または不足ファイルの説明。
/// @param[in] errorCode Win32 のエラー番号。該当しない場合は 0。
/// @return ゲームの終了コードを取得できなかったことを示す 1。
int ReportFailure(std::wstring message, DWORD errorCode = ERROR_SUCCESS)
{
    if (errorCode != ERROR_SUCCESS) {
        message += L"\n\nWindows エラー " + std::to_wstring(errorCode);
    }
    MessageBoxW(nullptr, message.c_str(), L"ゲームの起動エラー", MB_OK | MB_ICONERROR);
    return 1;
}

/// @brief ゲーム側の作業ディレクトリを設定して起動し、終了までプロセスハンドルを保持する。
/// @param[in] runtime ゲーム本体の絶対パス。
/// @param[in] content 配布したプロジェクト定義を含むディレクトリの絶対パス。
/// @param[in] arguments ランチャー名を除いたコマンドラインの原文。
/// @return ゲームの終了コード。起動や終了の確認に失敗した場合は 1。
/// @see https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw CreateProcessW
int StartAndWait(const std::filesystem::path& runtime, const std::filesystem::path& content, const wchar_t* arguments)
{
    // 先頭の実行ファイル名だけを差し替える。空引数、引用符、末尾のバックスラッシュは再解釈しない。
    std::wstring commandLine = L"\"" + runtime.native() + L"\"";
    if (arguments && *arguments != L'\0') {
        commandLine += L' ';
        commandLine += arguments;
    }

    // 起動元の作業ディレクトリや PATH に同名ファイルがあっても、配布物のゲーム本体だけを起動する。
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(runtime.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        content.c_str(), &startup, &child)) {
        const DWORD errorCode = GetLastError();
        return ReportFailure(L"ゲームを起動できませんでした。\n" + runtime.native(), errorCode);
    }
    CloseHandle(child.hThread);

    // ゲーム終了まで待ち、Editor や起動スクリプトが実際の終了コードを受け取れるようにする。
    if (WaitForSingleObject(child.hProcess, INFINITE) != WAIT_OBJECT_0) {
        const DWORD errorCode = GetLastError();
        CloseHandle(child.hProcess);
        return ReportFailure(L"ゲームの終了を待機できませんでした。", errorCode);
    }
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(child.hProcess, &exitCode)) {
        const DWORD errorCode = GetLastError();
        CloseHandle(child.hProcess);
        return ReportFailure(L"ゲームの終了コードを取得できませんでした。", errorCode);
    }
    CloseHandle(child.hProcess);
    return static_cast<int>(exitCode);
}

/// @brief ランチャーの隣から配布物を解決し、必須ファイルを確認して起動する。
/// @param[in] arguments ランチャー名を除いたコマンドラインの原文。
/// @return ゲームの終了コード。必須ファイルの不足や起動失敗の場合は 1。
int RunPackage(const wchar_t* arguments)
{
    // ショートカットからの起動でも、ランチャー自身の絶対パスを基準にする。
    constexpr DWORD PATH_CAPACITY = 32768;
    std::wstring launcher(PATH_CAPACITY, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, launcher.data(), PATH_CAPACITY);
    if (length == 0 || length >= PATH_CAPACITY) {
        const DWORD errorCode = GetLastError();
        return ReportFailure(L"配布フォルダを特定できませんでした。", errorCode);
    }
    launcher.resize(length);

    // 配布物の一部だけを移動したときは、不足している場所を明示し、別のプロジェクトを開かない。
    const auto data = std::filesystem::path(launcher).parent_path() / L"Data";
    const auto runtime = data / L"Binaries" / L"Win64" / L"GameRuntime.exe";
    const auto content = data / L"Content";
    const auto project = content / L".fbzz_proj";
    const auto manifest = data / L"Manifest" / L"game.manifest.toml";
    for (const auto& required : {runtime, project, manifest}) {
        std::error_code error;
        if (!std::filesystem::is_regular_file(required, error)) {
            return ReportFailure(L"ゲームに必要なファイルが見つかりません。\n" + required.native()
                                 + L"\n\n起動用 EXE と Data フォルダを同じ場所に展開してください。");
        }
    }
    return StartAndWait(runtime, content, arguments);
}

} // namespace
} // namespace fbzz::package_launcher

/// @brief 配布版の起動用 EXE からゲーム本体へ引数を渡す。
/// @param[in] arguments 実行ファイル名に続く引数の原文。
/// @return ゲームの終了コード。起動に失敗した場合は 1。
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int)
{
    return fbzz::package_launcher::RunPackage(arguments);
}
