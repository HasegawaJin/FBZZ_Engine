/// @file    FileIO.hpp
/// @brief   ファイルの存在確認・テキスト / バイナリ入出力・原子的書き込み・コピー・改名・更新時刻。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Win32 / 標準ライブラリの差を吸収し、エンジン内のファイル入出力を集約する。
/// @note 読み書き失敗は bool や空配列で返し、例外は使わない。
#pragma once
#include <Core/Api.hpp>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef CopyFile
#undef CopyFile
#endif

/// @note Windows.h が先に include された翻訳単位では CopyFile が
/// @note       CopyFileA へマクロ置換され公開 API 名まで変わるため、
/// @note       衝突するマクロをヘッダ境界で解除する。
namespace fbzz::util::file_io {

/// @brief ファイルまたはディレクトリが存在するかを返す。
/// @param[in] path 調べる UTF-8 パス。
FBZZ_CORE_API bool Exists(const std::string& path);
/// @brief const char* は std::string と std::filesystem::path の両方に暗黙変換できて曖昧になるため、string 版へ明示転送する。
inline bool Exists(const char* path) { return Exists(std::string(path)); }
/// @brief ファイルまたはディレクトリが存在するかを返す。
/// @param[in] path 調べるパス。
/// @note UTF-8 変換を呼び出し側に意識させないため path を直接受け取る版を用意する。
FBZZ_CORE_API bool Exists(const std::filesystem::path& path);

/// @brief UTF-8 パスのテキストファイルをテキストモードで読み込む。
/// @param[in] path 読み込むファイルの UTF-8 パス。
/// @param[out] outText テキストモードで読み込んだ文字列。開けなければ未変更。
/// @return 開いて読み込めたら true。
FBZZ_CORE_API bool ReadText(const std::string& path, std::string& outText);
/// @brief ReadText の const char* 版。string 版へ転送する。
inline bool ReadText(const char* path, std::string& out) { return ReadText(std::string(path), out); }
/// @brief テキストファイルを改行を変換せずに読み込む。
/// @param[in] path 読み込むファイルのパス。
/// @param[out] outText 改行を変換せず読み込んだ文字列。開けなければ未変更。
/// @return 開いて読み込めたら true。
FBZZ_CORE_API bool ReadText(const std::filesystem::path& path, std::string& outText);
/// @brief UTF-8 パスへテキストをテキストモードで書き込む。
/// @param[in] path 書き込み先の UTF-8 パス。親ディレクトリは作らない。
/// @param[in] text 書き込む文字列。
/// @return 書き込みに成功したら true。
FBZZ_CORE_API bool WriteText(const std::string& path, const std::string& text);
/// @brief const char* は string / filesystem::path 双方に変換可能なため、定数文字列は string 版へ明示転送する。
inline bool WriteText(const char* path, const std::string& text) { return WriteText(std::string(path), text); }
/// @brief テキストを改行を変換せず書き込む。親ディレクトリが無ければ作る。
/// @param[in] path 書き込み先。
/// @param[in] text 書き込む文字列。
/// @return 書き込みに成功したら true。
FBZZ_CORE_API bool WriteText(const std::filesystem::path& path, const std::string& text);

/// @brief 一時ファイル経由でテキストを書き込み、成功したときだけ置き換える。
/// @note 同一フォルダのテンポラリへ書いてから置き換える。失敗時は「無傷の旧版」が残り、途中まで書けたファイルは残らない。
/// @note ofstream は開いた瞬間に切り詰めるため、高頻度上書き (オートセーブ等) での原本破損を防ぐのに使う。
/// @note ドット始まりで拡張子 .tmp の一時名は、AssetBrowser の非表示規則と AssetDatabase の監視除外規則に従う。
/// @param[in] path 置換先の UTF-8 パス。
/// @param[in] text 書き込む文字列。
/// @return すべて成功したら true。失敗時は元のファイルを保つ。
FBZZ_CORE_API bool WriteTextAtomic(const std::string& path, const std::string& text);
/// @brief 同じディレクトリ内で、一時ファイルから対象ファイルを置換する。
/// @param[in] path 置換先のファイルパス。
/// @param[in] data 呼び出し終了まで有効な書き込み元。byteCount が 0 の場合は nullptr を許す。
/// @param[in] byteCount data から書き込むバイト数。
/// @return 書き込み、フラッシュ、クローズ、置換がすべて成功した場合に true。失敗時は旧版を保持する。
FBZZ_CORE_API bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount);
/// @brief WriteBinaryAtomic と同じ。失敗した段階と Win32 エラーを error に返す。
/// @param[out] error 成功なら空。失敗時は Win32 エラー (system_category)。
/// @param[out] failedStep 失敗した段階の名前 (create-temp / write / rename など)。成功なら空。
FBZZ_CORE_API bool WriteBinaryAtomic(const std::filesystem::path& path, const void* data, size_t byteCount, std::error_code& error, std::string& failedStep);
/// @brief 逐次バイナリ書き込み用の ofstream を開く。
/// @note 逐次バイナリ書き込み用の ofstream を開く。
/// @note メッシュ等は構造体を順に write するため、所有する stream を呼び出し側へ返す。
/// @param[in] path 書き込み先。親ディレクトリが無ければ作る。
/// @return 開いた stream。親を作れない場合は閉じた stream。
FBZZ_CORE_API std::ofstream OpenBinaryWriter(const std::filesystem::path& path);
/// @brief ファイル全体をバイト列として読み込む。
/// @param[in] path 読み込むバイナリファイルのパス。
/// @param[out] outBytes ファイルの内容。開けない場合、空のファイル、読み取り失敗時は空になる。
/// @return 読み込みに成功したら true。
FBZZ_CORE_API bool ReadBinary(const std::filesystem::path& path, std::vector<uint8_t>& outBytes);
/// @brief バイト列をファイルへ書き込む。親ディレクトリが無ければ作る。
/// @param[in] path 書き込み先。
/// @param[in] data 書き込み元。byteCount が 0 の場合は nullptr を許す。
/// @param[in] byteCount 書き込むバイト数。
/// @return 書き込みに成功したら true。
FBZZ_CORE_API bool WriteBinary(const std::filesystem::path& path, const void* data, size_t byteCount);

/// @brief ファイルをコピーする。コピー先の親ディレクトリが無ければ作る。
/// @param[in] sourcePath コピー元。
/// @param[in] destinationPath コピー先。
/// @param[in] overwrite true なら既存のコピー先を上書きする。
/// @return コピーに成功したら true。
FBZZ_CORE_API bool CopyFile(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
/// @brief CopyFile と同じ。
/// @note Windows.h の CopyFile マクロが呼び出し側で再定義された場合の互換エイリアス。
/// @note DirectXTex / WIC 等が本ヘッダーの後に Windows.h を取り込むと CopyFile(...) が CopyFileA/W(...) に置換されるため。
FBZZ_CORE_API bool CopyFileA(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
/// @brief CopyFile と同じ。
FBZZ_CORE_API bool CopyFileW(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath, bool overwrite = true);
/// @brief ファイルまたはディレクトリの名前を変える。移動先の親ディレクトリが無ければ作る。
/// @param[in] sourcePath 変更元。
/// @param[in] destinationPath 変更後のパス。
/// @return 成功したら true。
FBZZ_CORE_API bool Rename(const std::filesystem::path& sourcePath, const std::filesystem::path& destinationPath);

/// @brief 最終更新時刻を返す。
/// @note ファイルまたはディレクトリの最終更新時刻を返す。存在しない場合はデフォルト値 ({}) を返す。
/// @param[in] path ファイルまたはディレクトリ。
FBZZ_CORE_API std::filesystem::file_time_type LastWriteTime(const std::filesystem::path& path);

} // namespace fbzz::util::file_io
