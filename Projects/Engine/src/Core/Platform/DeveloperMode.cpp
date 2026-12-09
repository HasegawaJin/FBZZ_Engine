/// @file    DeveloperMode.cpp
/// @brief   開発者モードの判定。起動引数・環境変数・設定の 3 つを合わせる。
/// @author  Hasegawa Jin
/// @date    2026-09-19
/// @see Docs/design/developer-mode.md
#include "Engine/Core/Platform/DeveloperMode.hpp"
#include <Core/Logger/Logger.hpp>
#include "DeveloperModeLaunch.hpp"
#include "DeveloperModeState.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <shellapi.h>

#include <iterator>
#include <string>

namespace fbzz::core {
namespace {

/// @note プロセス既定の開発者モード状態。テストが ScopedDeveloperModeState で差し替えない限りこれが現在になる。
developer_mode_detail::DeveloperModeState g_defaultState;
developer_mode_detail::DeveloperModeState* g_currentState = &g_defaultState;

/// @brief 環境変数 FBZZ_DEVELOPER_MODE が "1" か。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/processenv/nf-processenv-getenvironmentvariablew GetEnvironmentVariableW のバッファ長と変数が存在しない場合の規定。
bool DeveloperEnvironmentFlag()
{
    wchar_t value[8] = {};
    const DWORD length = GetEnvironmentVariableW(L"FBZZ_DEVELOPER_MODE", value, static_cast<DWORD>(std::size(value)));
    return length == 1 && value[0] == L'1';
}

} // namespace

namespace developer_mode_detail {

DeveloperModeState& CurrentDeveloperModeState()
{
    return *g_currentState;
}

DeveloperModeState* SetCurrentDeveloperModeState(DeveloperModeState* state)
{
    DeveloperModeState* const previous = g_currentState;
    g_currentState = state ? state : &g_defaultState;
    return previous;
}

} // namespace developer_mode_detail

bool detail::HasDeveloperLaunchFlag(std::wstring_view commandLine)
{
    // パスの中の --developer を拾わないよう、Windows の引数分割規則を使う。
    const std::wstring terminated(commandLine);
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(terminated.c_str(), &argc);
    if (!argv) {
        return false;
    }
    bool found = false;
    for (int i = 1; i < argc && !found; ++i) {
        found = std::wstring_view(argv[i]) == L"--developer";
    }
    LocalFree(argv);
    return found;
}

void DeveloperMode::InitFromCommandLine()
{
    auto& state = developer_mode_detail::CurrentDeveloperModeState();
    state.forcedByLaunch = detail::HasDeveloperLaunchFlag(GetCommandLineW()) || DeveloperEnvironmentFlag();
    if (state.forcedByLaunch)
        FBZZ_LOG_INFO("DeveloperMode: enabled by a startup argument or an environment variable");
}

bool DeveloperMode::IsEnabled()
{
    const auto& state = developer_mode_detail::CurrentDeveloperModeState();
    return state.forcedByLaunch || state.preference;
}

bool DeveloperMode::IsForcedByLaunch()
{
    return developer_mode_detail::CurrentDeveloperModeState().forcedByLaunch;
}

bool DeveloperMode::Preference()
{
    return developer_mode_detail::CurrentDeveloperModeState().preference;
}

void DeveloperMode::SetPreference(bool enabled)
{
    developer_mode_detail::CurrentDeveloperModeState().preference = enabled;
}

} // namespace fbzz::core
