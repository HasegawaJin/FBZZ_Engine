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

/// @return 拡張子をドット付きで返す（例 `.scene`）。
FBZZ_CORE_API std::string GetExtension(const std::string& path);
/// @return パスの末尾のファイル名を返す（例 `main.scene`）。
FBZZ_CORE_API std::string GetFilename(const std::string& path);
/// @return パスから親ディレクトリを取り出す（例 `Assets/Scenes/`）。
FBZZ_CORE_API std::string GetDirectory(const std::string& path);
/// @note NormalizePathSeparators — Windows / POSIX の区切り文字を '/' に統一する。
/// @note Editor / AssetBrowser / Serializer が同じ文字列表現で比較できるよう Engine 側に集約する。
FBZZ_CORE_API std::string NormalizePathSeparators(std::string path, bool trimTrailingSlash = true);
/// @note SamePathText — OS API に問い合わせず、正規化した文字列として同一パスかを比較する。
/// @note 存在しない出力先や仮想 Assets パスも比較対象になるため filesystem::equivalent は使えない。
FBZZ_CORE_API bool        SamePathText(const std::string& firstPath, const std::string& secondPath);
/// @note true は末尾区切りを長さ1まで除去する従来契約。false は末尾区切りと長さを保持する。
/// @note 比較は byte の大小・区切りだけを折り畳み、一時文字列を確保しない。
FBZZ_CORE_API bool SamePathText(std::string_view firstPath, std::string_view secondPath, bool trimTrailingSlash);
/// @note IsChildPathText — path が root 自身、または root 配下の文字列パスかを判定する。
/// @note AssetBrowser のマウント判定は未作成パスも扱うため、文字列だけで完結させる。
FBZZ_CORE_API bool        IsChildPathText(const std::string& path, const std::string& root);

/// @note UTF-8 変換を呼び出し側に意識させないため path を直接受け取る API を他ヘッダーに用意している。Windows では
/// @note       filesystem::path が wchar_t ベースなので変換コストもかからない。
FBZZ_CORE_API std::filesystem::path FromUtf8(const std::string& path);
FBZZ_CORE_API std::string           ToUtf8(const std::filesystem::path& path);
FBZZ_CORE_API std::filesystem::path RelativePath(const std::filesystem::path& path, const std::filesystem::path& root);
FBZZ_CORE_API std::filesystem::path MakeAbsolute(const std::filesystem::path& path);
FBZZ_CORE_API bool                  SamePath(const std::filesystem::path& firstPath, const std::filesystem::path& secondPath);

} // namespace fbzz::util::path_util
