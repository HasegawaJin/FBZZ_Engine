/// @file    PackageUserData.hpp
/// @brief   構造化配布の実行時に限り、ゲームごとのユーザー領域を Engine と Graphics に渡す。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#pragma once
#include <Core/Api.hpp>
#include <filesystem>
#include <string_view>

namespace fbzz::util::package_user_data {

/// @brief ユーザー領域を作り、旧配布の進行と設定が残っていれば未保存のものだけをコピーする。
/// @param[in] packageRoot 配布先の最上位ディレクトリの絶対パス。
/// @param[in] localAppData ユーザー別の書き込み領域の絶対パス。
/// @param[in] projectId 配布時に確定した単一ディレクトリ名。
/// @return 用意したユーザー領域。パスが不正または保存先を作れない場合は空パス。
[[nodiscard]] FBZZ_CORE_API std::filesystem::path Prepare(const std::filesystem::path& packageRoot,
    const std::filesystem::path& localAppData, std::string_view projectId);

/// @brief ランタイムのワーカー起動前に、プロセス共通の保存先を一度だけ確定する。
/// @param[in] packageRoot 配布先の最上位ディレクトリ。
/// @param[in] projectId 配布されたプロジェクト ID。
/// @return 保存先を設定できた場合だけ true。既存の設定は変更しない。
[[nodiscard]] FBZZ_CORE_API bool Initialize(const std::filesystem::path& packageRoot, std::string_view projectId);

/// @brief 初期化後は各スレッドが同じ読み取り専用のルートを参照する。
/// @return プロセス終了まで有効な保存先。従来配布、Editor、開発実行では空パス。
[[nodiscard]] FBZZ_CORE_API const std::filesystem::path& Root();

} // namespace fbzz::util::package_user_data
