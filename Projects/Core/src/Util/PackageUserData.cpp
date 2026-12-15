/// @file    PackageUserData.cpp
/// @brief   配布フォルダーの移動や更新で失われないユーザー別の保存先を用意する。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#include <Core/Util/PackageUserData.hpp>
#include <Core/Util/PackageLayout.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Logger/Logger.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <string>
#include <system_error>

namespace fbzz::util::package_user_data {
namespace {

/// @brief スレッドの起動前だけ書き込み、配布用のゲーム本体を終了するまで保持する。
std::filesystem::path& UserRoot()
{
    static std::filesystem::path root;
    return root;
}

/// @brief 既存のジャンクションなどを介して保存先が指定した領域の外にそれるのを防ぐ。
bool EnsureDirectoryWithoutRedirect(const std::filesystem::path& path)
{
    if (!dir_util::EnsureDirectory(path)) {
        return false;
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
        && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

/// @brief 旧配布にある通常ファイルだけを移行候補とし、別のプロセスが先に保存した場合も上書きしない。
void ImportLegacyFile(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    const DWORD parent = GetFileAttributesW(source.parent_path().c_str());
    if (parent == INVALID_FILE_ATTRIBUTES || (parent & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return;
    }
    const DWORD attributes = GetFileAttributesW(source.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        return;
    }

    std::error_code error;
    std::filesystem::copy_file(source, destination, std::filesystem::copy_options::skip_existing, error);
    if (error) {
        FBZZ_LOG_WARN("Package: could not import the previous user file [%ls]", source.c_str());
    }
}

} // namespace

std::filesystem::path Prepare(const std::filesystem::path& packageRoot, const std::filesystem::path& localAppData,
    std::string_view projectId)
{
    if (!packageRoot.is_absolute() || !localAppData.is_absolute() || !package_layout::IsSafeProjectId(projectId)) {
        return {};
    }
    const auto base = localAppData.lexically_normal() / L"FBZZ";
    const auto profile = base / std::filesystem::path(projectId);
    if (!EnsureDirectoryWithoutRedirect(base) || !EnsureDirectoryWithoutRedirect(profile)) {
        return {};
    }

    // 既存の値を確認する前に、保存先の各階層がユーザー領域に残ることを確かめる。
    for (const auto* directory : {L"Saves", L"Config", L"Logs", L"Saved", L"Saved/Crashes",
                                  L"Cache", L"Cache/PipelineCache", L"Cache/StreamCache", L"Cache/Shaders"}) {
        if (!EnsureDirectoryWithoutRedirect(profile / directory)) {
            return {};
        }
    }
    for (const auto* file : {L"Saves/save0.toml", L"Config/settings.toml"}) {
        ImportLegacyFile(packageRoot / file, profile / file);
    }
    return profile;
}

bool Initialize(const std::filesystem::path& packageRoot, std::string_view projectId)
{
    if (!UserRoot().empty()) {
        return false;
    }
    // 保存先を解決できないときも、インストール先やカレントディレクトリには書き込まない。
    constexpr auto VARIABLE = L"LOCALAPPDATA";
    const DWORD required = GetEnvironmentVariableW(VARIABLE, nullptr, 0);
    if (required <= 1) {
        return false;
    }
    std::wstring directory(required, L'\0');
    const DWORD count = GetEnvironmentVariableW(VARIABLE, directory.data(), required);
    if (count == 0 || count >= required) {
        return false;
    }
    directory.resize(count);
    UserRoot() = Prepare(packageRoot, directory, projectId);
    return !UserRoot().empty();
}

const std::filesystem::path& Root()
{
    return UserRoot();
}

} // namespace fbzz::util::package_user_data
