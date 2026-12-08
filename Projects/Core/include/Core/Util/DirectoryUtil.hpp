/// @file    DirectoryUtil.hpp
/// @brief   ディレクトリの判定・列挙・作成・削除・再帰コピーと、カレント / 実行ファイルのディレクトリ取得。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Win32 / 標準ライブラリの差を吸収し、エンジン内のディレクトリ操作を集約する。
/// @note 失敗は bool や空配列で返し、例外は使わない。
#pragma once
#include <Core/Api.hpp>
#include <filesystem>
#include <string>
#include <vector>

#ifdef GetCurrentDirectory
#undef GetCurrentDirectory
#endif

/// @note Windows.h が先に include された翻訳単位では GetCurrentDirectory が
/// @note       GetCurrentDirectoryA へマクロ置換され公開 API 名まで変わるため、
/// @note       衝突するマクロをヘッダ境界で解除する。
namespace fbzz::util::dir_util {

FBZZ_CORE_API bool IsDirectory(const std::string& path);

FBZZ_CORE_API std::vector<std::string> ListFiles(const std::string& dir,
                                                 const std::string& ext = "");
FBZZ_CORE_API std::vector<std::filesystem::path> ListFiles(const std::filesystem::path& directory);
/// @note directory 以下の通常ファイルを再帰的に列挙する。
/// @note Editor のビルド配布やホットリロード監視が同じ列挙規則を使えるようにする。
FBZZ_CORE_API std::vector<std::filesystem::path> ListFilesRecursive(const std::filesystem::path& directory);
FBZZ_CORE_API std::vector<std::filesystem::path> ListDirectories(const std::filesystem::path& directory);
/// @note ファイルとディレクトリの両方を返す (. / .. を除く)
FBZZ_CORE_API std::vector<std::string> ListAll(const std::string& directory);

FBZZ_CORE_API bool EnsureDirectory(const std::string& path);
/// @note const char* は std::string / std::filesystem::path の両方に変換でき曖昧になるため、UTF-8 として string 版へ寄せる。
inline bool EnsureDirectory(const char* path) { return EnsureDirectory(std::string(path)); }
FBZZ_CORE_API bool EnsureDirectory(const std::filesystem::path& path);
/// @note parent_path() が空でない場合だけ親ディレクトリを作成する。
/// @note 呼び出し側で空親パスを特別扱いせず、ファイルコピー・書き込み前処理を共通化する。
FBZZ_CORE_API bool EnsureParentDirectory(const std::filesystem::path& path);
FBZZ_CORE_API bool CopyDirectoryRecursive(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
FBZZ_CORE_API bool RemoveAll(const std::filesystem::path& path);

FBZZ_CORE_API std::filesystem::path GetCurrentDirectory();
/// @note Windows.h の GetCurrentDirectory マクロが呼び出し側で再定義された場合の互換エイリアス。
/// @note 本ヘッダーの後に Windows.h を include する TU では GetCurrentDirectory() が GetCurrentDirectoryA/W() に置換されるため。
FBZZ_CORE_API std::filesystem::path GetCurrentDirectoryA();
FBZZ_CORE_API std::filesystem::path GetCurrentDirectoryW();

/// @note 実行ファイルが存在するディレクトリを返す。
/// @note アセット・設定ファイルの基点として複数の起動モジュールが使うため Core に集約する。
FBZZ_CORE_API std::filesystem::path GetExecutableDirectory();

} // namespace fbzz::util::dir_util
