/// @file    AssetUsage.hpp
/// @brief   保存されている参照をたどり、シーンやスクリプトから使われている素材を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include "AssetAudit.hpp"
#include "MeshPlacement.hpp"
#include <cstddef>
#include <optional>
#include <stop_token>
#include <vector>

namespace fbzz::editor::assetaudit {

class AuditInventory;
class ReferenceResolver;

/// @brief 参照をたどった結果。添字は AuditInventory::Files と同じ。
struct AssetUsage {
    std::vector<bool> used; ///< シーン・スクリプト・プロジェクト設定・データファイルのどれかからたどれるなら true。
    std::vector<std::optional<std::size_t>> referrers; ///< そのファイルを参照しているファイルの 1 つ。無ければ nullopt。
    std::vector<MeshPlacement> placements; ///< LOD を持たずに置かれているメッシュ。使われていないファイルにあるものも含む。
};

/// @brief 保存されている参照を全て読み、起点からたどれるファイルを求める。
/// @param[in] inventory Assets のファイル一覧。
/// @param[in,out] resolver 文字列をファイルへ引き当てる。
/// @param[in,out] progress 進み具合の書き込み先。
/// @param[in] stop 停止要求。
/// @param[in,out] coverage 読めなかったファイルを足す先。
/// @note 起点は、配布するシーンとデータファイル・スクリプト・プロジェクト設定。どのシーンが実行時に開かれるかは保存内容から決まらないので、全て起点にする。
[[nodiscard]] AssetUsage TraceAssetUsage(const AuditInventory& inventory, ReferenceResolver& resolver, AuditProgress& progress,
    const std::stop_token& stop, AuditCoverage& coverage);

/// @brief 使われていない素材を、大きい順に並べる。
/// @param[in] inventory Assets のファイル一覧。
/// @param[in] usage TraceAssetUsage の結果。
/// @note 配布しないファイル・シーン・コード・データファイル・拡張子の分からないファイルと、編集にだけ使う素材 (地形ブラシなど) は挙げない。
[[nodiscard]] std::vector<UnusedAsset> ListUnusedAssets(const AuditInventory& inventory, const AssetUsage& usage);

} // namespace fbzz::editor::assetaudit
