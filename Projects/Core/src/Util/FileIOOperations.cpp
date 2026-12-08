/// @file    FileIOOperations.cpp
/// @brief   ファイルの存在確認・コピー・改名・更新時刻の Win32 実装。
/// @author  Hasegawa Jin
/// @date    2026-05-21

#include <Core/Util/FileIO.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

/// @note Win32 の A/W マクロが file_io の同名関数を置換しないようにする。
#ifdef CopyFile
#undef CopyFile
#endif

namespace fbzz::util::file_io {

bool Exists(const std::string& path)
{
    const DWORD attributes = GetFileAttributesW(StringUtils::ToWide(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES;
}

bool CopyFile(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite)
{
    if (!dir_util::EnsureParentDirectory(destinationPath)) {
        return false;
    }
    std::error_code error;
    const auto options = overwrite
        ? std::filesystem::copy_options::overwrite_existing
        : std::filesystem::copy_options::none;
    std::filesystem::copy_file(sourcePath, destinationPath, options, error);
    return !error;
}

bool CopyFileA(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite)
{
    return CopyFile(sourcePath, destinationPath, overwrite);
}

bool CopyFileW(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite)
{
    return CopyFile(sourcePath, destinationPath, overwrite);
}

bool Rename(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath)
{
    if (!dir_util::EnsureParentDirectory(destinationPath)) {
        return false;
    }
    std::error_code error;
    std::filesystem::rename(sourcePath, destinationPath, error);
    return !error;
}

bool Exists(const std::filesystem::path& path)
{
    // filesystem::path::c_str() は Windows で const wchar_t* を返すため、
    // GetFileAttributesW に直接渡せて UTF-8 変換が不要。
    DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES;
}

std::filesystem::file_time_type LastWriteTime(const std::filesystem::path& path)
{
    std::error_code error;
    const auto writeTime = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type{} : writeTime;
}

} // namespace fbzz::util::file_io
