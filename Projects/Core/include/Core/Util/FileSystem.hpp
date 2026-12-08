/// @file    FileSystem.hpp
/// @brief   ファイル・ディレクトリ操作ユーティリティ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Win32 / 標準ライブラリの差を吸収し、エンジン内のパス処理を集約する。
/// @note 読み書き失敗は bool や空配列で返し、例外は使わない。
#pragma once
#include <Core/Api.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef CopyFile
#undef CopyFile
#endif

#ifdef GetCurrentDirectory
#undef GetCurrentDirectory
#endif

namespace fbzz::util {

/// @note Windows.h が先に include された翻訳単位では CopyFile / GetCurrentDirectory が
/// @note       CopyFileA/GetCurrentDirectoryA へマクロ置換され公開 API 名まで変わるため、
/// @note       ファイル操作をこのクラスへ集約し衝突するマクロをヘッダ境界で解除する。
class FileSystem {
public:
    FBZZ_CORE_API static bool        Exists(const std::string& path);
    /// @note const char* は std::string と std::filesystem::path の両方に暗黙変換できて曖昧になるため、string 版へ明示転送する。
    static bool        Exists(const char* path) { return Exists(std::string(path)); }
    FBZZ_CORE_API static bool        IsDirectory(const std::string& path);
    /// @return 拡張子をドット付きで返す（例 `.scene`）。
    FBZZ_CORE_API static std::string GetExtension(const std::string& path);
    /// @return パスの末尾のファイル名を返す（例 `main.scene`）。
    FBZZ_CORE_API static std::string GetFilename(const std::string& path);
    /// @return パスから親ディレクトリを取り出す（例 `Assets/Scenes/`）。
    FBZZ_CORE_API static std::string GetDirectory(const std::string& path);
    /// @note NormalizePathSeparators — Windows / POSIX の区切り文字を '/' に統一する。
    /// @note Editor / AssetBrowser / Serializer が同じ文字列表現で比較できるよう Engine 側に集約する。
    FBZZ_CORE_API static std::string NormalizePathSeparators(std::string path, bool trimTrailingSlash = true);
    /// @note SamePathText — OS API に問い合わせず、正規化した文字列として同一パスかを比較する。
    /// @note 存在しない出力先や仮想 Assets パスも比較対象になるため filesystem::equivalent は使えない。
    FBZZ_CORE_API static bool        SamePathText(const std::string& firstPath, const std::string& secondPath);
    /// @note true は末尾区切りを長さ1まで除去する従来契約。false は末尾区切りと長さを保持する。
    /// @note 比較は byte の大小・区切りだけを折り畳み、一時文字列を確保しない。
    FBZZ_CORE_API static bool SamePathText(std::string_view firstPath, std::string_view secondPath, bool trimTrailingSlash);
    /// @note IsChildPathText — path が root 自身、または root 配下の文字列パスかを判定する。
    /// @note AssetBrowser のマウント判定は未作成パスも扱うため、文字列だけで完結させる。
    FBZZ_CORE_API static bool        IsChildPathText(const std::string& path, const std::string& root);

    FBZZ_CORE_API static std::vector<std::string> ListFiles(const std::string& dir,
                                               const std::string& ext = "");
    FBZZ_CORE_API static std::vector<std::filesystem::path> ListFiles(const std::filesystem::path& directory);
    /// @note directory 以下の通常ファイルを再帰的に列挙する。
    /// @note Editor のビルド配布やホットリロード監視が同じ列挙規則を使えるようにする。
    FBZZ_CORE_API static std::vector<std::filesystem::path> ListFilesRecursive(const std::filesystem::path& directory);
    FBZZ_CORE_API static std::vector<std::filesystem::path> ListDirectories(const std::filesystem::path& directory);
    /// @note ファイルとディレクトリの両方を返す (. / .. を除く)
    FBZZ_CORE_API static std::vector<std::string> ListAll(const std::string& directory);

    FBZZ_CORE_API static bool EnsureDirectory(const std::string& path);
    /// @note const char* は std::string / std::filesystem::path の両方に変換でき曖昧になるため、UTF-8 として string 版へ寄せる。
    static bool EnsureDirectory(const char* path) { return EnsureDirectory(std::string(path)); }
    FBZZ_CORE_API static bool EnsureDirectory(const std::filesystem::path& path);
    /// @note parent_path() が空でない場合だけ親ディレクトリを作成する。
    /// @note 呼び出し側で空親パスを特別扱いせず、ファイルコピー・書き込み前処理を共通化する。
    FBZZ_CORE_API static bool EnsureParentDirectory(const std::filesystem::path& path);
    FBZZ_CORE_API static bool CopyFile(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
    /// @note Windows.h の CopyFile マクロが呼び出し側で再定義された場合の互換エイリアス。
    /// @note DirectXTex / WIC 等が本ヘッダーの後に Windows.h を取り込むと CopyFile(...) が CopyFileA/W(...) に置換されるため。
    FBZZ_CORE_API static bool CopyFileA(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
    FBZZ_CORE_API static bool CopyFileW(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
    FBZZ_CORE_API static bool CopyDirectoryRecursive(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
    FBZZ_CORE_API static bool RemoveAll(const std::filesystem::path& path);
    FBZZ_CORE_API static bool Rename(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath);

    /// @param[in] path 読み込むファイルの UTF-8 パス。
    /// @param[out] outText テキストモードで読み込んだ文字列。開けなければ未変更。
    FBZZ_CORE_API static bool ReadText(const std::string& path, std::string& outText);
    static bool ReadText(const char* path, std::string& out) { return ReadText(std::string(path), out); }
    FBZZ_CORE_API static bool WriteText(const std::string& path, const std::string& text);
    /// @note const char* は string / filesystem::path 双方に変換可能なため、定数文字列は string 版へ明示転送する。
    static bool WriteText(const char* path, const std::string& text) { return WriteText(std::string(path), text); }

    /// @note 同一フォルダのテンポラリへ書いてから置き換える。失敗時は「無傷の旧版」が残り、途中まで書けたファイルは残らない。
    /// @note ofstream は開いた瞬間に切り詰めるため、高頻度上書き (オートセーブ等) での原本破損を防ぐのに使う。
    /// @note ドット始まりで拡張子 .tmp の一時名は、AssetBrowser の非表示規則と AssetDatabase の監視除外規則に従う。
    FBZZ_CORE_API static bool WriteTextAtomic(const std::string& path, const std::string& text);
    /// @brief 同じディレクトリ内で、一時ファイルから対象ファイルを置換する。
    /// @param[in] path 置換先のファイルパス。
    /// @param[in] data 呼び出し終了まで有効な書き込み元。byteCount が 0 の場合は nullptr を許す。
    /// @param[in] byteCount data から書き込むバイト数。
    /// @return 書き込み、フラッシュ、クローズ、置換がすべて成功した場合に true。失敗時は旧版を保持する。
    FBZZ_CORE_API static bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount);
    /// @brief WriteBinaryAtomic と同じ。失敗した段階と Win32 エラーを error に返す。
    /// @param[out] error 成功なら空。失敗時は Win32 エラー (system_category)。
    /// @param[out] failedStep 失敗した段階の名前 (create-temp / write / rename など)。成功なら空。
    FBZZ_CORE_API static bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount, std::error_code& error, std::string& failedStep);
    /// @note 逐次バイナリ書き込み用の ofstream を開く。
    /// @note メッシュ等は構造体を順に write するため、所有する stream を呼び出し側へ返す。
    FBZZ_CORE_API static std::ofstream OpenBinaryWriter(const std::filesystem::path& path);
    /// @param[in] path 読み込むバイナリファイルのパス。
    /// @param[out] outBytes ファイルの内容。開けない場合、空のファイル、読み取り失敗時は空になる。
    FBZZ_CORE_API static bool ReadBinary(const std::filesystem::path& path, std::vector<uint8_t>& outBytes);
    FBZZ_CORE_API static bool WriteBinary(const std::filesystem::path& path, const void* data, size_t byteCount);

    /// @name std::filesystem::path オーバーロード
    /// @{
    /// @note UTF-8 変換を呼び出し側に意識させないため path を直接受け取る版を用意する。Windows では
    /// @note       filesystem::path が wchar_t ベースなので変換コストもかからない。
    FBZZ_CORE_API static bool                   Exists(const std::filesystem::path& path);
    /// @param[in] path 読み込むファイルのパス。
    /// @param[out] outText 改行を変換せず読み込んだ文字列。開けなければ未変更。
    FBZZ_CORE_API static bool                   ReadText(const std::filesystem::path& path, std::string& outText);
    FBZZ_CORE_API static bool                   WriteText(const std::filesystem::path& path, const std::string& text);
    FBZZ_CORE_API static std::filesystem::path  PathFromUtf8(const std::string& path);
    FBZZ_CORE_API static std::string            PathToUtf8(const std::filesystem::path& path);
    FBZZ_CORE_API static std::filesystem::path  RelativePath(const std::filesystem::path& path, const std::filesystem::path& root);
    FBZZ_CORE_API static std::filesystem::path  MakeAbsolute(const std::filesystem::path& path);
    FBZZ_CORE_API static bool                   SamePath(const std::filesystem::path& firstPath, const std::filesystem::path& secondPath);
    FBZZ_CORE_API static std::filesystem::path  GetCurrentDirectory();
    /// @note Windows.h の GetCurrentDirectory マクロが呼び出し側で再定義された場合の互換エイリアス。
    /// @note 本ヘッダーの後に Windows.h を include する TU では GetCurrentDirectory() が GetCurrentDirectoryA/W() に置換されるため。
    FBZZ_CORE_API static std::filesystem::path  GetCurrentDirectoryA();
    FBZZ_CORE_API static std::filesystem::path  GetCurrentDirectoryW();

    /// @note 実行ファイルが存在するディレクトリを返す。
    /// @note アセット・設定ファイルの基点として複数の起動モジュールが使うため Engine に集約する。
    FBZZ_CORE_API static std::filesystem::path  GetExecutableDirectory();

    /// @note ファイルまたはディレクトリの最終更新時刻を返す。存在しない場合はデフォルト値 ({}) を返す。
    FBZZ_CORE_API static std::filesystem::file_time_type LastWriteTime(const std::filesystem::path& path);
    /// @}
};

} // namespace fbzz::util
