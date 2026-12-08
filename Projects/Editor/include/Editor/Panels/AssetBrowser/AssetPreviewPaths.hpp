/// @file    AssetPreviewPaths.hpp
/// @brief   サムネイルが読むファイルの更新時刻と、読み込み用パスへの変換。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <filesystem>
#include <string>

namespace fbzz::editor::assetthumbnail {

/// @brief ファイルの最終更新時刻を返す。サムネイルを作り直すかの判定に使う。
/// @param[in] path UTF-8 のファイルパス。
/// @return 更新時刻。ファイルが無い・読めないときは epoch (file_time_type{})。
[[nodiscard]] std::filesystem::file_time_type ReadLastWriteTime(const std::string& path);

/// @brief アセット参照のパスを、ResourceManager が読める実ファイルのパスへ変換する。
/// @param[in] path        区切りが / でも \ でもよいパス。.mat 内のテクスチャ参照は Assets/ 相対で保存される。
/// @param[in] projectRoot プロジェクトのルート。空なら変換しない。
/// @return "Assets/" で始まり projectRoot が空でなければ projectRoot + "/" + path。それ以外は区切りを / にそろえただけのパス。
[[nodiscard]] std::string ToTextureLoadPath(const std::string& path, const std::string& projectRoot);

} // namespace fbzz::editor::assetthumbnail
