/// @file    AtomicFileReplace.hpp
/// @brief   書き込み済み一時ファイルを公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#pragma once
#include <Core/Api.hpp>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <system_error>

namespace fbzz::util {

/// @brief 同一ボリュームの一時ファイルを既存の対象と原子的に置き換える。
/// @param[in] temporary 置き換え元の一時ファイル。target と同じボリュームにあること。
/// @param[in] target 置き換えられる対象のファイル。
/// @return 成功なら空のエラー。失敗時は原因のエラーコード。
/// @note 削除共有で開いた読み手は古いファイルをそのまま読める。失敗時は一時ファイルを保持する。
[[nodiscard]] FBZZ_CORE_API std::error_code ReplaceFileAtomic(const std::filesystem::path& temporary,
                                                               const std::filesystem::path& target);

/// @brief 一時的な共有違反を待つ再試行の回数と間隔。
struct TransientRetryPolicy {
    unsigned m_maxAttempts = 6;     ///< 最初の 1 回を含む試行回数の上限。
    unsigned m_initialDelayMs = 10; ///< 最初の失敗後の待ち時間。以後は倍々にする。
    unsigned m_maxDelayMs = 200;    ///< 1 回あたりの待ち時間の上限。
};

/// @brief 書いた直後のファイルをウイルス対策・インデクサーが開いている間だけ起きる Win32 エラーかを返す。
/// @param[in] win32Error GetLastError() 相当のコード。
/// @return ERROR_ACCESS_DENIED または ERROR_SHARING_VIOLATION なら true。
/// @see https://learn.microsoft.com/windows/win32/debug/system-error-codes--0-499- ERROR_ACCESS_DENIED (5) / ERROR_SHARING_VIOLATION (32)
[[nodiscard]] FBZZ_CORE_API bool IsTransientSharingError(uint32_t win32Error);

/// @brief 一時的な共有違反のときだけ、短い待ちを挟んで有限回やり直す。
/// @param[in] attempt 1 回の試行。成功なら 0、失敗なら Win32 エラーコードを返す。
/// @param[in] policy 試行回数と待ち時間。
/// @param[in] sleep 待ち処理 (ミリ秒)。空なら実際に Sleep する。試験では偽物を渡して待ちを記録する。
/// @return 最後の試行の結果。成功なら 0。共有違反以外のエラーはやり直さずそのまま返す。
/// @see https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-movefileexw 書き込み直後のファイルの改名は、他のプロセスが開いていると失敗しうる。
[[nodiscard]] FBZZ_CORE_API uint32_t RetryOnTransientSharingError(const std::function<uint32_t()>& attempt,
                                                                   const TransientRetryPolicy& policy = {},
                                                                   const std::function<void(unsigned)>& sleep = {});

/// @brief 作成先が空いているときだけ、書き込み済みのファイルをその名前へ改名する。
/// @param[in] source 同一ボリュームの書き込み済みファイル。
/// @param[in] destination 作成先。既に存在すれば失敗し、上書きしない。
/// @return 成功なら空。失敗時は最後の Win32 エラー (system_category)。共有違反は RetryOnTransientSharingError で再試行する。
/// @see https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-movefileexw MOVEFILE_WRITE_THROUGH (MOVEFILE_REPLACE_EXISTING を付けない)。
[[nodiscard]] FBZZ_CORE_API std::error_code MoveFileNoReplace(const std::filesystem::path& source,
                                                               const std::filesystem::path& destination);

} // namespace fbzz::util
