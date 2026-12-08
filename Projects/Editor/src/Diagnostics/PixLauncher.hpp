/// @file    PixLauncher.hpp
/// @brief   インストール済みの PIX UI のパス検証と、明示した外部起動。
/// @author  Hasegawa Jin
/// @date    2026-10-02
#pragma once

#include <filesystem>
#include <string>

namespace fbzz::editor {

/// @note 検証済みの標準インストールだけが通常起動の既定になる。実行ファイルの探索パスは使わない。
[[nodiscard]] std::filesystem::path DefaultPixInstalledDirectory();

/// @return false なら実行ファイルを変えない。選んだディレクトリが別のインストールへ落ちることはない。
[[nodiscard]] bool ResolvePixUiExecutable(const std::filesystem::path& installedDirectory,
                                         std::filesystem::path& executable,
                                         std::string& error);

/// @note PIX の UI だけを開く。キャプチャ・注入・Editor の再起動・プロジェクトの変更はしない。
/// @see https://learn.microsoft.com/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessw Explicit application name avoids executable search and whitespace ambiguity.
[[nodiscard]] bool LaunchPixUi(const std::filesystem::path& executable, std::string& error);

} // namespace fbzz::editor
