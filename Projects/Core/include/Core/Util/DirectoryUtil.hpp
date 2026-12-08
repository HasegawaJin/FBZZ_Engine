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

/// @brief パスが既存のディレクトリかを返す。
/// @param[in] path 調べる UTF-8 パス。
/// @return ディレクトリなら true。存在しない、またはファイルなら false。
FBZZ_CORE_API bool IsDirectory(const std::string& path);

/// @brief directory 直下のファイルを列挙する。サブディレクトリは含めない。
/// @param[in] dir 列挙する UTF-8 のディレクトリ。
/// @param[in] ext 絞り込む拡張子（ドット付き、例 `.scene`）。空なら全ファイル。
/// @return `dir\\名前` 形式のパス。ディレクトリを開けなければ空。
FBZZ_CORE_API std::vector<std::string> ListFiles(const std::string& dir,
                                                 const std::string& ext = "");
/// @brief directory 直下の通常ファイルを列挙する。
/// @param[in] directory 列挙するディレクトリ。
/// @return 通常ファイルのパス。開けなければ空。
FBZZ_CORE_API std::vector<std::filesystem::path> ListFiles(const std::filesystem::path& directory);
/// @brief directory 以下の通常ファイルを再帰的に列挙する。
/// @param[in] directory 列挙の起点。アクセス拒否のディレクトリは飛ばす。
/// @note directory 以下の通常ファイルを再帰的に列挙する。
/// @note Editor のビルド配布やホットリロード監視が同じ列挙規則を使えるようにする。
FBZZ_CORE_API std::vector<std::filesystem::path> ListFilesRecursive(const std::filesystem::path& directory);
/// @brief directory 直下のサブディレクトリを列挙する。
/// @param[in] directory 列挙するディレクトリ。
/// @return サブディレクトリのパス。開けなければ空。
FBZZ_CORE_API std::vector<std::filesystem::path> ListDirectories(const std::filesystem::path& directory);
/// @brief directory 直下のファイルとディレクトリをすべて列挙する。
/// @param[in] directory 列挙する UTF-8 のディレクトリ。
/// @note ファイルとディレクトリの両方を返す (. / .. を除く)
/// @return `directory\\名前` 形式のパス。開けなければ空。
FBZZ_CORE_API std::vector<std::string> ListAll(const std::string& directory);

/// @brief ディレクトリが無ければ親も含めて作る。
/// @param[in] path UTF-8 のディレクトリパス。空なら何もせず true。
/// @return 作成した、または既にあれば true。
FBZZ_CORE_API bool EnsureDirectory(const std::string& path);
/// @brief const char* は std::string / std::filesystem::path の両方に変換でき曖昧になるため、UTF-8 として string 版へ寄せる。
inline bool EnsureDirectory(const char* path) { return EnsureDirectory(std::string(path)); }
/// @brief ディレクトリが無ければ親も含めて作る。
/// @param[in] path ディレクトリのパス。空なら何もせず true。
/// @return 作成した、または既にあれば true。
FBZZ_CORE_API bool EnsureDirectory(const std::filesystem::path& path);
/// @brief path の親ディレクトリを作る。
/// @param[in] path 親を作る対象のファイルパス。
/// @return 親が空、作成した、または既にあれば true。
/// @note parent_path() が空でない場合だけ親ディレクトリを作成する。
/// @note 呼び出し側で空親パスを特別扱いせず、ファイルコピー・書き込み前処理を共通化する。
FBZZ_CORE_API bool EnsureParentDirectory(const std::filesystem::path& path);
/// @brief sourcePath の内容を destinationPath へ再帰的にコピーする。
/// @param[in] sourcePath コピー元のディレクトリ。
/// @param[in] destinationPath コピー先。無ければ作る。
/// @param[in] overwrite true なら既存ファイルを上書きする。
/// @return コピーに成功したら true。
FBZZ_CORE_API bool CopyDirectoryRecursive(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
/// @brief ファイルまたはディレクトリを中身ごと削除する。
/// @param[in] path 削除対象。
/// @return 存在しない、または削除できたら true。
FBZZ_CORE_API bool RemoveAll(const std::filesystem::path& path);

/// @brief カレントディレクトリを返す。
/// @return 取得に失敗した場合は空のパス。
FBZZ_CORE_API std::filesystem::path GetCurrentDirectory();
/// @brief GetCurrentDirectory と同じ。
/// @note Windows.h の GetCurrentDirectory マクロが呼び出し側で再定義された場合の互換エイリアス。
/// @note 本ヘッダーの後に Windows.h を include する TU では GetCurrentDirectory() が GetCurrentDirectoryA/W() に置換されるため。
FBZZ_CORE_API std::filesystem::path GetCurrentDirectoryA();
/// @brief GetCurrentDirectory と同じ。
FBZZ_CORE_API std::filesystem::path GetCurrentDirectoryW();

/// @brief 実行ファイルのあるディレクトリを返す。
/// @note 実行ファイルが存在するディレクトリを返す。
/// @note アセット・設定ファイルの基点として複数の起動モジュールが使うため Core に集約する。
FBZZ_CORE_API std::filesystem::path GetExecutableDirectory();

} // namespace fbzz::util::dir_util
