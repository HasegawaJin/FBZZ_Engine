/// @file    PathUtil.hpp
/// @brief   パス文字列の分解・正規化・比較と、UTF-8 / std::filesystem::path の変換。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note ファイルシステムの状態を変えず、読み書きもしない。実在確認や入出力は FileIO.hpp / DirectoryUtil.hpp が担う。
/// @note 読み書き失敗は bool や空値で返し、例外は使わない。
#pragma once
#include <Core/Api.hpp>
#include <filesystem>
#include <string>
#include <string_view>

namespace fbzz::util::path_util {

/// @brief パス中の最後のドット以降を、ドット付きで取り出す。
/// @param[in] path 対象のパス。
/// @return 拡張子（例 `.scene`）。ドットが無ければ空。
FBZZ_CORE_API std::string GetExtension(const std::string& path);
/// @brief パスの末尾のファイル名を取り出す。
/// @param[in] path 対象のパス。
/// @return ファイル名（例 `main.scene`）。
FBZZ_CORE_API std::string GetFilename(const std::string& path);
/// @brief パスから親ディレクトリを取り出す。
/// @param[in] path 対象のパス。
/// @return 親ディレクトリ（例 `Assets/Scenes/`）。
FBZZ_CORE_API std::string GetDirectory(const std::string& path);
/// @brief Windows / POSIX の区切り文字を '/' に統一する。
/// @param[in] path 正規化する UTF-8 のパス。
/// @param[in] trimTrailingSlash true なら末尾の区切りを取り除く。
/// @return 正規化したパス。
/// @note Editor / AssetBrowser / Serializer が同じ文字列表現で比較できるよう Engine 側に集約する。
FBZZ_CORE_API std::string NormalizePathSeparators(std::string path, bool trimTrailingSlash = true);
/// @brief OS API に問い合わせず、正規化した文字列として同一パスかを比較する。
/// @param[in] firstPath 比較するパス。
/// @param[in] secondPath 比較するもう一方のパス。
/// @note 存在しない出力先や仮想 Assets パスも比較対象になるため filesystem::equivalent は使えない。
FBZZ_CORE_API bool        SamePathText(const std::string& firstPath, const std::string& secondPath);
/// @brief 割り当てなしで、正規化した文字列として同一パスかを比較する。
/// @param[in] firstPath 比較するパス。
/// @param[in] secondPath 比較するもう一方のパス。
/// @param[in] trimTrailingSlash true なら末尾の区切りを長さ 1 まで取り除いて比べ、false なら末尾の区切りと長さを保つ。
/// @note 比較は byte の大小・区切りだけを折り畳み、一時文字列を確保しない。
FBZZ_CORE_API bool SamePathText(std::string_view firstPath, std::string_view secondPath, bool trimTrailingSlash);
/// @brief path が root 自身、または root 配下の文字列パスかを判定する。
/// @param[in] path 判定するパス。
/// @param[in] root 基準のディレクトリパス。
/// @note AssetBrowser のマウント判定は未作成パスも扱うため、文字列だけで完結させる。
FBZZ_CORE_API bool        IsChildPathText(const std::string& path, const std::string& root);

/// @brief UTF-8 変換を呼び出し側に意識させないため path を直接受け取る API を他ヘッダーに用意している。Windows では
/// @note       filesystem::path が wchar_t ベースなので変換コストもかからない。
FBZZ_CORE_API std::filesystem::path FromUtf8(const std::string& path);
/// @brief filesystem::path を UTF-8 文字列へ変換する。
FBZZ_CORE_API std::string           ToUtf8(const std::filesystem::path& path);
/// @brief root を基準にした path の相対パスを返す。
/// @param[in] path 対象のパス。
/// @param[in] root 基準のディレクトリ。
FBZZ_CORE_API std::filesystem::path RelativePath(const std::filesystem::path& path, const std::filesystem::path& root);
/// @brief path を絶対パスにして返す。
FBZZ_CORE_API std::filesystem::path MakeAbsolute(const std::filesystem::path& path);
/// @brief OS に問い合わせて、2 つのパスが同じ実体を指すかを返す。
FBZZ_CORE_API bool                  SamePath(const std::filesystem::path& firstPath, const std::filesystem::path& secondPath);

} // namespace fbzz::util::path_util
