/// @file    PackageReport.hpp
/// @brief   配布直前のファイル数と容量を JSON に記録する。
/// @author  Hasegawa Jin
/// @date    2026-12-15
#pragma once

#include <filesystem>
#include <string>

namespace fbzz::editor {

struct BuildSettings;

/// @brief 配布物の内訳、容量上位のファイル、収録シーンを build-report.json に書き込む。
/// @param[in] packageRoot 最終配置を終えた配布用一時ディレクトリ。
/// @param[in] settings 配布形式、製品名、バージョンを決定したビルド設定。
/// @param[in] configuration SDK の実際のビルド構成名。
/// @param[out] reason 失敗時に集計または書き込みの失敗理由を格納する。成功時は空。
/// @return レポート自身を除く全ファイルを集計し、記録できたら true。
/// @note 容量はバイト単位。記録するパスはすべて packageRoot からの相対パス。
[[nodiscard]] bool WritePackageReport(const std::filesystem::path& packageRoot, const BuildSettings& settings,
                                      const std::string& configuration, std::string& reason);

} // namespace fbzz::editor
