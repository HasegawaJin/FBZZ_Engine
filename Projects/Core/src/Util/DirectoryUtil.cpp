/// @file    DirectoryUtil.cpp
/// @brief   ディレクトリの列挙・作成・削除・再帰コピーと、カレント / 実行ファイルのディレクトリ取得の Win32 実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

/// @note Win32 の A/W マクロが dir_util の同名関数を置換しないようにする。
#ifdef GetCurrentDirectory
#undef GetCurrentDirectory
#endif

namespace fbzz::util::dir_util {

bool IsDirectory(const std::string& path)
{
    const DWORD attributes = GetFileAttributesW(StringUtils::ToWide(path).c_str());
    return (attributes != INVALID_FILE_ATTRIBUTES) && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

std::vector<std::string> ListFiles(const std::string& directory, const std::string& extension)
{
    std::vector<std::string> result;
    const std::wstring searchPattern = StringUtils::ToWide(directory + "\\*");

    WIN32_FIND_DATAW entry;
    const HANDLE search = FindFirstFileW(searchPattern.c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        return result;
    }

    do {
        if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        const std::string name = StringUtils::ToNarrow(entry.cFileName);
        if (extension.empty() || path_util::GetExtension(name) == extension)
            result.push_back(directory + "\\" + name);
    } while (FindNextFileW(search, &entry));

    FindClose(search);
    return result;
}

std::vector<std::filesystem::path> ListFiles(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> result;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_regular_file(error))
            result.push_back(entry.path());
    }
    return result;
}

std::vector<std::filesystem::path> ListFilesRecursive(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> result;
    std::error_code error;
    std::filesystem::recursive_directory_iterator entryIterator(
        directory,
        std::filesystem::directory_options::skip_permission_denied,
        error);
    const std::filesystem::recursive_directory_iterator end;

    while (!error && entryIterator != end) {
        if (entryIterator->is_regular_file(error))
            result.push_back(entryIterator->path());
        entryIterator.increment(error);
    }

    return result;
}

std::vector<std::filesystem::path> ListDirectories(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> result;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_directory(error))
            result.push_back(entry.path());
    }
    return result;
}

std::vector<std::string> ListAll(const std::string& directory)
{
    std::vector<std::string> result;
    const std::wstring searchPattern = StringUtils::ToWide(directory + "\\*");

    WIN32_FIND_DATAW entry;
    const HANDLE search = FindFirstFileW(searchPattern.c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) {
        return result;
    }

    do {
        const std::string name = StringUtils::ToNarrow(entry.cFileName);
        if (name == "." || name == "..") {
            continue;
        }
        result.push_back(directory + "\\" + name);
    } while (FindNextFileW(search, &entry));

    FindClose(search);
    return result;
}

bool EnsureDirectory(const std::string& path)
{
    return EnsureDirectory(path_util::FromUtf8(path));
}

bool EnsureDirectory(const std::filesystem::path& path)
{
    if (path.empty()) {
        return true;
    }
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) {
        return true;
    }
    error.clear();
    return std::filesystem::create_directories(path, error) || !error;
}

bool EnsureParentDirectory(const std::filesystem::path& path)
{
    const std::filesystem::path parent = path.parent_path();
    return parent.empty() || EnsureDirectory(parent);
}

bool CopyDirectoryRecursive(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite)
{
    if (!EnsureDirectory(destinationPath)) {
        return false;
    }
    std::error_code error;
    const auto options = std::filesystem::copy_options::recursive |
        (overwrite ? std::filesystem::copy_options::overwrite_existing
                   : std::filesystem::copy_options::none);
    std::filesystem::copy(sourcePath, destinationPath, options, error);
    return !error;
}

bool RemoveAll(const std::filesystem::path& path)
{
    std::error_code error;
    if (!std::filesystem::exists(path, error)) {
        return true;
    }
    error.clear();
    std::filesystem::remove_all(path, error);
    return !error;
}

std::filesystem::path GetCurrentDirectory()
{
    std::error_code error;
    const std::filesystem::path current = std::filesystem::current_path(error);
    return error ? std::filesystem::path{} : current;
}

std::filesystem::path GetCurrentDirectoryA()
{
    return GetCurrentDirectory();
}

std::filesystem::path GetCurrentDirectoryW()
{
    return GetCurrentDirectory();
}

std::filesystem::path GetExecutableDirectory()
{
    // GetModuleFileNameW(nullptr) は現在の exe のフルパスを返す。
    // parent_path() でディレクトリを取り出し、アセット・設定ファイルの基点として使う。
    wchar_t buffer[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return std::filesystem::path(buffer).parent_path();
}

} // namespace fbzz::util::dir_util
