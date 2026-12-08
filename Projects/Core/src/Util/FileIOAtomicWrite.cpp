/// @file    FileIOAtomicWrite.cpp
/// @brief   一時ファイルへの書き込みと同一ディレクトリ内での公開。
/// @author  Hasegawa Jin
/// @date    2026-11-21

#include <Core/Util/FileIO.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/AtomicFileReplace.hpp>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace fbzz::util {

namespace {

HANDLE CreateSiblingTemporaryFile(const std::filesystem::path& targetPath, std::filesystem::path& temporaryPath)
{
    constexpr unsigned MAX_ATTEMPTS = 64;
    constexpr uint64_t EXHAUSTED_NONCE = std::numeric_limits<uint64_t>::max();
    static std::atomic<uint64_t> nextNonce{1};

    for (unsigned attempt = 0; attempt < MAX_ATTEMPTS; ++attempt) {
        // スレッドごとに異なる連番を確保し、上限に達したら古い名前の再利用を避ける。
        uint64_t nonce = nextNonce.load(std::memory_order_relaxed);
        while (nonce != EXHAUSTED_NONCE
            && !nextNonce.compare_exchange_weak(nonce, nonce + 1, std::memory_order_relaxed)) {
        }
        if (nonce == EXHAUSTED_NONCE) {
            return INVALID_HANDLE_VALUE;
        }

        temporaryPath = targetPath.parent_path() / (L"." + targetPath.filename().wstring() + L"."
            + std::to_wstring(::GetCurrentProcessId()) + L"." + std::to_wstring(nonce) + L".tmp");
        // 同じディレクトリに排他的に作成し、名前が衝突した既存ファイルは保持する。
        /// @see https://learn.microsoft.com/windows/win32/api/fileapi/nf-fileapi-createfilew CREATE_NEW の排他的作成。
        const HANDLE temporaryHandle = ::CreateFileW(temporaryPath.c_str(), GENERIC_WRITE, 0, nullptr,
            CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (temporaryHandle != INVALID_HANDLE_VALUE) {
            return temporaryHandle;
        }

        const DWORD error = ::GetLastError();
        const bool nameAlreadyExists = error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS;
        if (!nameAlreadyExists) {
            return INVALID_HANDLE_VALUE;
        }
    }
    return INVALID_HANDLE_VALUE;
}

/// @note 書き込みに失敗した場合もハンドルを閉じ、呼び出し元が一時ファイルを削除できるようにする。
bool WriteAndCloseTemporaryFile(HANDLE temporaryHandle, const char* data, size_t byteCount)
{
    constexpr size_t WRITE_CHUNK_BYTES = 1024U * 1024U;
    bool writeSucceeded = true;
    size_t byteOffset = 0;
    while (byteOffset < byteCount) {
        const DWORD requestedBytes = static_cast<DWORD>(std::min(byteCount - byteOffset, WRITE_CHUNK_BYTES));
        DWORD writtenBytes = 0;
        const BOOL writeCallSucceeded = ::WriteFile(temporaryHandle, data + byteOffset, requestedBytes, &writtenBytes, nullptr);
        if (!writeCallSucceeded || writtenBytes == 0) {
            writeSucceeded = false;
            break;
        }
        byteOffset += writtenBytes;
    }

    const bool flushed = writeSucceeded && ::FlushFileBuffers(temporaryHandle) != FALSE;
    const bool closed = ::CloseHandle(temporaryHandle) != FALSE;
    return flushed && closed;
}

} // namespace

bool IsTransientSharingError(uint32_t win32Error)
{
    return win32Error == ERROR_ACCESS_DENIED || win32Error == ERROR_SHARING_VIOLATION;
}

uint32_t RetryOnTransientSharingError(const std::function<uint32_t()>& attempt,
                                      const TransientRetryPolicy& policy,
                                      const std::function<void(unsigned)>& sleep)
{
    const unsigned maxAttempts = std::max(1U, policy.m_maxAttempts);
    unsigned delayMs = policy.m_initialDelayMs;
    uint32_t result = 0;
    for (unsigned index = 0; index < maxAttempts; ++index) {
        result = attempt();
        if (result == 0 || !IsTransientSharingError(result)) {
            return result;
        }
        if (index + 1 == maxAttempts) {
            break;
        }
        if (sleep) {
            sleep(delayMs);
        } else {
            ::Sleep(delayMs);
        }
        delayMs = std::min(delayMs * 2, policy.m_maxDelayMs);
    }
    return result;
}

std::error_code MoveFileNoReplace(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    const uint32_t status = RetryOnTransientSharingError([&]() -> uint32_t {
        /// @see https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-movefileexw 既存の作成先は MOVEFILE_REPLACE_EXISTING なしで失敗する。
        if (::MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
            return 0;
        }
        return ::GetLastError();
    });
    return {static_cast<int>(status), std::system_category()};
}

std::error_code ReplaceFileAtomic(const std::filesystem::path& temporaryPath, const std::filesystem::path& targetPath)
{
    std::error_code error;
    const auto absoluteTarget = std::filesystem::absolute(targetPath, error);
    if (error) {
        return error;
    }

    // Windows の可変長の名前情報には、終端も含めて DWORD で渡せる大きさの領域だけを使う。
    const auto& absoluteTargetName = absoluteTarget.native();
    constexpr size_t MAX_TARGET_NAME_CHARS = (MAXDWORD - sizeof(FILE_RENAME_INFO) - sizeof(wchar_t)) / sizeof(wchar_t);
    if (absoluteTargetName.size() > MAX_TARGET_NAME_CHARS) {
        return {ERROR_FILENAME_EXCED_RANGE, std::system_category()};
    }

    FILE_RENAME_INFO renameInfo{};
    renameInfo.Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    renameInfo.FileNameLength = static_cast<DWORD>(absoluteTargetName.size() * sizeof(wchar_t));
    std::vector<uint8_t> renamePayload(sizeof(renameInfo) + renameInfo.FileNameLength + sizeof(wchar_t), 0);
    std::memcpy(renamePayload.data(), &renameInfo, sizeof(renameInfo));
    std::memcpy(renamePayload.data() + offsetof(FILE_RENAME_INFO, FileName),
                absoluteTargetName.data(), renameInfo.FileNameLength);

    const HANDLE temporaryHandle = ::CreateFileW(temporaryPath.c_str(), DELETE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (temporaryHandle == INVALID_HANDLE_VALUE) {
        return {static_cast<int>(::GetLastError()), std::system_category()};
    }

    // 削除共有された読み手を保持したまま、対象名を新しいファイルへ切り替える。
    /// @see https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_file_rename_information FILE_RENAME_POSIX_SEMANTICS による使用中のファイル名の置き換え。
    const BOOL replaced = ::SetFileInformationByHandle(temporaryHandle, FileRenameInfoEx,
        renamePayload.data(), static_cast<DWORD>(renamePayload.size()));
    const DWORD statusCode = replaced ? ERROR_SUCCESS : ::GetLastError();
    ::CloseHandle(temporaryHandle);
    if (replaced) {
        return {};
    }
    const bool extendedRenameUnavailable = statusCode == ERROR_INVALID_PARAMETER
        || statusCode == ERROR_NOT_SUPPORTED || statusCode == ERROR_INVALID_FUNCTION;
    if (extendedRenameUnavailable) {
        std::filesystem::rename(temporaryPath, targetPath, error);
        return error;
    }
    return {static_cast<int>(statusCode), std::system_category()};
}

namespace file_io {

bool WriteTextAtomic(const std::string& path, const std::string& text)
{
    return WriteBinaryAtomic(path_util::FromUtf8(path), text.data(), text.size());
}

bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount)
{
    std::error_code error;
    std::string failedStep;
    return WriteBinaryAtomic(path, data, byteCount, error, failedStep);
}

bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount,
                                   std::error_code& error, std::string& failedStep)
{
    error.clear();
    failedStep.clear();
    const auto fail = [&](const char* step, std::error_code cause) {
        failedStep = step;
        error = cause ? cause : std::error_code(static_cast<int>(::GetLastError()), std::system_category());
        return false;
    };
    if (path.empty()) {
        return fail("empty-path", std::make_error_code(std::errc::invalid_argument));
    }
    if (!data && byteCount > 0) {
        return fail("null-data", std::make_error_code(std::errc::invalid_argument));
    }

    std::error_code step;
    const auto targetPath = std::filesystem::absolute(path, step).lexically_normal();
    if (step) {
        return fail("absolute-path", step);
    }
    if (!dir_util::EnsureParentDirectory(targetPath)) {
        return fail("create-directory", {});
    }

    const DWORD attributes = ::GetFileAttributesW(targetPath.c_str());
    const bool targetIsReparsePoint = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT);
    if (targetIsReparsePoint) {
        return fail("target-is-reparse-point", std::make_error_code(std::errc::operation_not_permitted));
    }

    std::filesystem::path temporaryPath;
    const HANDLE temporaryHandle = CreateSiblingTemporaryFile(targetPath, temporaryPath);
    if (temporaryHandle == INVALID_HANDLE_VALUE) {
        return fail("create-temp", {});
    }

    // 書き込みとハンドルの解放を終えてから、同一ディレクトリ内で対象名へ公開する。
    const bool written = WriteAndCloseTemporaryFile(temporaryHandle, static_cast<const char*>(data), byteCount);
    if (!written) {
        const auto cause = std::error_code(static_cast<int>(::GetLastError()), std::system_category());
        std::filesystem::remove(temporaryPath, step);
        return fail("write-flush-close", cause);
    }
    // 書いた直後の大きなファイルは、ウイルス対策やインデクサーが開いている間だけ改名に失敗することがある。共有違反だけを短く再試行する。
    /// @see https://github.com/microsoft/STL/blob/main/stl/src/filesystem.cpp MSVC 標準ライブラリのファイル名変更処理（__std_fs_rename）。
    std::error_code renameError;
    const uint32_t renameStatus = RetryOnTransientSharingError([&]() -> uint32_t {
        std::error_code attemptError;
        std::filesystem::rename(temporaryPath, targetPath, attemptError);
        renameError = attemptError;
        if (!attemptError) {
            return 0;
        }
        return attemptError.category() == std::system_category() ? static_cast<uint32_t>(attemptError.value()) : ERROR_GEN_FAILURE;
    });
    if (renameStatus == 0) {
        return true;
    }
    std::filesystem::remove(temporaryPath, step);
    return fail("rename", renameError);
}

} // namespace file_io

} // namespace fbzz::util
