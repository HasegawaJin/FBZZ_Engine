/// @file    AiSetupService.cpp
/// @brief   AI 連携セットアップの実装。診断・Claude Desktop 登録・起動を Win32/FS 操作で行う。
/// @author  Hasegawa Jin
/// @date    2026-07-20
#include <Editor/Ai/AiSetupService.hpp>

#include <Editor/Ai/Bus/NamedPipeServer.hpp>
#include <Editor/Ai/Serialization/Json.hpp>
#include <Core/Util/PathUtil.hpp>

#include <toml++/toml.hpp>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

/// @note ShellExecuteW (Claude Desktop 起動) に必要。
#pragma comment(lib, "shell32.lib")

namespace fbzz::editor::ai {

namespace fs = std::filesystem;

namespace {

std::string GetEnvVar(const char* name)
{
    char buffer[1024];
    const DWORD length = GetEnvironmentVariableA(name, buffer, sizeof(buffer));
    return (length > 0 && length < sizeof(buffer)) ? std::string(buffer, length) : std::string{};
}

/// @brief claude_desktop_config.json の場所 (%APPDATA%\Claude\) を返す。
/// @return 設定ファイルのパス。APPDATA が未設定なら空。
fs::path DesktopConfigPath()
{
    const std::string appData = GetEnvVar("APPDATA");
    if (appData.empty()) {
        return {};
    }
    return fs::path(appData) / "Claude" / "claude_desktop_config.json";
}

/// @brief Editor 実行ファイルのあるディレクトリを返す。
/// @return ディレクトリのパス。EditorMcp 探索の起点にする。
fs::path ExecutableDir()
{
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
        return {};
    }
    return fs::path(buffer).parent_path();
}

/// @brief engineRoot ヒントと exe 位置の親探索で EditorMcp/dist/stdio.js を解決する。
/// @note Editor は `<repo>/build/<cfg>/Binaries/<cfg>/Editor/` から起動されるため、
///       リポジトリルートは実行時に確定しない。GameHub の Editor 探索と同じ遡り方式を使う。
std::string ResolveMcpStdioPath(const std::string& engineRootHint)
{
    std::error_code ec;
    const auto probe = [&ec](const fs::path& root) -> std::string {
        const fs::path candidate = root / "Projects" / "EditorMcp" / "dist" / "stdio.js";
        if (!fs::is_regular_file(candidate, ec)) {
            return {};
        }
        return util::path_util::ToUtf8(candidate);
    };

    if (!engineRootHint.empty()) {
        if (std::string found = probe(util::path_util::FromUtf8(engineRootHint)); !found.empty()) {
            return found;
        }
    }

    fs::path current = ExecutableDir();
    for (int depth = 0; depth < 10 && !current.empty(); ++depth) {
        if (std::string found = probe(current); !found.empty()) {
            return found;
        }
        const fs::path parent = current.parent_path();
        if (parent == current) {
            break;
        }
        current = parent;
    }
    return {};
}

/// @brief ファイル全体を読む。
/// @param[in] path 読むファイルのパス。
/// @return ファイルの内容。失敗時は空文字 (存在確認は呼び出し側で済ませる)。
std::string ReadTextFile(const fs::path& path)
{
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

/// @brief 通常インストーラ版 claude.exe の候補パスを広めに列挙する。
/// @note インストーラ版は %LOCALAPPDATA%\AnthropicClaude\claude.exe 直下だけでなく、
///       squirrel 形式の `"app-<version>\claude.exe"` サブフォルダに置かれる場合がある。
std::vector<fs::path> ClaudeExeCandidates(const std::string& localAppData)
{
    std::vector<fs::path> out;
    const fs::path base(localAppData);
    out.push_back(base / "AnthropicClaude" / "claude.exe");
    out.push_back(base / "Programs" / "Claude" / "Claude.exe");

    std::error_code ec;
    const fs::path anthropicDir = base / "AnthropicClaude";
    if (fs::exists(anthropicDir, ec) && fs::is_directory(anthropicDir, ec)) {
        for (const auto& entry : fs::directory_iterator(anthropicDir, ec)) {
            if (ec || !entry.is_directory(ec)) {
                continue;
            }
            out.push_back(entry.path() / "claude.exe");
        }
    }
    return out;
}

/// @brief PowerShell の Get-StartApps を経由して Claude を起動する (フォールバック)。
/// @note Microsoft Store (MSIX) 版は claude.exe への直接パスが存在せず、実体は権限制限された
///       WindowsApps 配下にあるため直接探索できない。Get-StartApps はアプリの種別を問わず
///       Start メニュー登録から AppID を引け、`shell:AppsFolder\<AppID>` 経由で起動できる。
bool LaunchViaStartApps()
{
    std::wstring command =
        L"powershell.exe -NoProfile -WindowStyle Hidden -Command "
        L"\"$a = Get-StartApps | Where-Object { $_.Name -like '*Claude*' } | Select-Object -First 1; "
        L"if ($a) { Start-Process ('shell:AppsFolder\\' + $a.AppID) }\"";

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    PROCESS_INFORMATION processInfo{};
    const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                                         CREATE_NO_WINDOW, nullptr, nullptr, &startupInfo, &processInfo);
    if (!created) {
        return false;
    }
    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return true;
}

/// @brief 実行中プロセス一覧から "claude.exe" / "Claude.exe" を探し、PID を返す (未検出は 0)。
/// @note Claude Desktop を多重起動すると GPUCache フォルダの取り合いになり "Unable to move
///       the cache" / ERROR_ACCESS_DENIED (0x5) を引き起こすことがある。起動前に既存プロセスの
///       有無を確認し、あれば新規起動ではなく前面表示に切り替える。
DWORD FindRunningClaudeProcessId()
{
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return 0;
    }

    DWORD foundPid = 0;
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, L"claude.exe") == 0) {
                foundPid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return foundPid;
}

struct FindWindowContext {
    DWORD targetPid = 0; ///< 探すウィンドウの持ち主のプロセス ID。
    HWND  found = nullptr; ///< 見つかったトップレベルウィンドウ。見つからなければ nullptr。
};

BOOL CALLBACK FindTopWindowForProcess(HWND hwnd, LPARAM lParam)
{
    auto* context = reinterpret_cast<FindWindowContext*>(lParam);
    DWORD windowPid = 0;
    GetWindowThreadProcessId(hwnd, &windowPid);
    if (windowPid == context->targetPid && IsWindowVisible(hwnd)) {
        context->found = hwnd;
        // 発見したので列挙を打ち切る
        return FALSE;
    }
    return TRUE;
}

/// @brief 既に起動している Claude Desktop のトップウィンドウを前面に出す。
/// @param[in] pid Claude Desktop のプロセス ID。
/// @return 前面に出せたら true。ウィンドウが見つからなければ false。
bool FocusRunningClaudeWindow(DWORD pid)
{
    FindWindowContext context;
    context.targetPid = pid;
    EnumWindows(FindTopWindowForProcess, reinterpret_cast<LPARAM>(&context));
    if (context.found == nullptr) {
        return false;
    }

    if (IsIconic(context.found)) {
        ShowWindow(context.found, SW_RESTORE);
    }
    SetForegroundWindow(context.found);
    return true;
}

} // namespace

AiSetupStatus AiSetupService::Inspect(const std::string& engineRootHint)
{
    AiSetupStatus status;

    // node.exe: Claude クライアントが MCP サーバを spawn するのに必要。
    wchar_t nodePath[MAX_PATH];
    status.nodeFound = SearchPathW(nullptr, L"node.exe", nullptr, MAX_PATH, nodePath, nullptr) > 0;

    status.mcpStdioPath = ResolveMcpStdioPath(engineRootHint);
    status.mcpDistFound = !status.mcpStdioPath.empty();

    const fs::path configPath = DesktopConfigPath();
    std::error_code ec;
    if (!configPath.empty() && fs::exists(configPath, ec)) {
        status.desktopConfigFound = true;
        const std::optional<JsonValue> parsed = ParseJson(ReadTextFile(configPath));
        if (!parsed.has_value() || !parsed->IsObject()) {
            status.desktopConfigBroken = true;
        } else if (const JsonValue* servers = parsed->Find("mcpServers")) {
            if (const JsonValue* entry = servers->Find("fbzz-editor")) {
                status.desktopRegistered = true;
                if (const JsonValue* env = entry->Find("env")) {
                    if (const JsonValue* permission = env->Find("FBZZ_MCP_PERMISSION")) {
                        if (permission->IsString()) {
                            status.desktopPermission = permission->AsString();
                        }
                    }
                }
            }
        }
    }
    return status;
}

bool AiSetupService::RegisterClaudeDesktop(const std::string& stdioJsPath,
                                           const std::string& permission,
                                           std::string& error)
{
    if (stdioJsPath.empty()) {
        error = "stdio.js was not found. Run npm run build in EditorMcp.";
        return false;
    }
    const fs::path configPath = DesktopConfigPath();
    if (configPath.empty()) {
        error = "The APPDATA environment variable is not available.";
        return false;
    }

    // 既存 config を読み、他の MCP サーバ登録を保持したまま fbzz-editor だけ更新する。
    JsonValue root = JsonValue::MakeObject();
    std::error_code ec;
    if (fs::exists(configPath, ec)) {
        std::string parseError;
        const std::optional<JsonValue> parsed = ParseJson(ReadTextFile(configPath), &parseError);
        if (!parsed.has_value() || !parsed->IsObject()) {
            // 解析不能な既存設定を上書きすると他ツールの登録を壊すため、安全側で中止する。
            error = "Aborted because the existing claude_desktop_config.json cannot be parsed: " + parseError;
            return false;
        }
        root = *parsed;
    } else {
        fs::create_directories(configPath.parent_path(), ec);
        if (ec) {
            error = "Cannot create the config folder: " + ec.message();
            return false;
        }
    }

    JsonValue args = JsonValue::MakeArray();
    args.Push(JsonValue(stdioJsPath));
    JsonValue env = JsonValue::MakeObject();
    env.Set("FBZZ_MCP_PERMISSION", JsonValue(permission));
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("command", JsonValue("node"));
    entry.Set("args", std::move(args));
    entry.Set("env", std::move(env));

    JsonValue servers = JsonValue::MakeObject();
    if (const JsonValue* existing = root.Find("mcpServers"); existing != nullptr && existing->IsObject()) {
        servers = *existing;
    }
    servers.Set("fbzz-editor", std::move(entry));
    root.Set("mcpServers", std::move(servers));

    std::ofstream output(configPath, std::ios::binary | std::ios::trunc);
    if (!output) {
        error = "Cannot write to claude_desktop_config.json.";
        return false;
    }
    output << SerializeJson(root);
    return true;
}

std::string AiSetupService::BuildClaudeCodeCommand(const std::string& stdioJsPath,
                                                   const std::string& permission)
{
    return "claude mcp add fbzz-editor -e FBZZ_MCP_PERMISSION=" + permission
         + " -- node \"" + stdioJsPath + "\"";
}

std::string AiSetupService::BuildCodexMcpConfig(std::string_view stdioJsPath, std::string_view permission)
{
    if (permission != "dry-run" && permission != "write") {
        permission = "read";
    }

    // TOML へ変換するときに Windows パスの区切りと引用符をエスケープする。
    /// @see https://developers.openai.com/codex/mcp Model Context Protocol の config.toml examples
    toml::table settings;
    toml::table environment;
    environment.insert("FBZZ_EDITOR_PIPE", DEFAULT_EDITOR_COMMAND_BUS_PIPE);
    environment.insert("FBZZ_MCP_PERMISSION", permission);
    settings.insert("command", "node");
    settings.insert("args", toml::array{stdioJsPath});
    settings.insert("env", std::move(environment));

    toml::table servers;
    servers.insert("fbzz_editor", std::move(settings));
    toml::table configuration;
    configuration.insert("mcp_servers", std::move(servers));
    std::ostringstream output;
    output << configuration << '\n';
    return output.str();
}

bool AiSetupService::LaunchClaudeDesktop(std::string& error)
{
    // 0. 既に起動中なら多重起動しない。二重起動は GPUCache フォルダの取り合いで
    // "Unable to move the cache" (ERROR_ACCESS_DENIED) の原因になるため、
    // 既存プロセスのウィンドウを前面に出すだけに留める。
    if (const DWORD runningPid = FindRunningClaudeProcessId(); runningPid != 0) {
        // 失敗してもタスクバーには存在するので致命的ではない
        FocusRunningClaudeWindow(runningPid);
        return true;
    }

    const std::string localAppData = GetEnvVar("LOCALAPPDATA");
    if (localAppData.empty()) {
        error = "The LOCALAPPDATA environment variable is not available.";
        return false;
    }

    // 1. 通常インストーラ版: claude.exe への直接パスが見つかればそれを起動する。
    std::error_code ec;
    for (const fs::path& candidate : ClaudeExeCandidates(localAppData)) {
        if (fs::exists(candidate, ec)) {
            const HINSTANCE result = ShellExecuteW(nullptr, L"open", candidate.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            // ShellExecute は 32 以下がエラー
            if (reinterpret_cast<INT_PTR>(result) > 32) {
                return true;
            }
        }
    }

    // 2. Microsoft Store (MSIX) 版などのフォールバック。
    if (LaunchViaStartApps()) {
        return true;
    }

    error = "The Claude Desktop executable was not found. Launch it manually.";
    return false;
}

} // namespace fbzz::editor::ai
