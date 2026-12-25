/// @file    DuplicateFiles.hpp
/// @brief   中身が 1 バイトも違わないファイルを探す。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include "AssetAudit.hpp"
#include <stop_token>
#include <vector>

namespace fbzz::editor::assetaudit {

class AuditInventory;
struct AssetUsage;

/// @brief 配布するファイルのうち、中身が同じ組を、1 つにまとめたときに減る量の多い順に並べる。
/// @param[in] inventory Assets のファイル一覧。
/// @param[in] usage TraceAssetUsage の結果。それぞれのファイルが使われているかを結果に添える。
/// @param[in,out] progress 進み具合の書き込み先。
/// @param[in] stop 停止要求。
/// @note 空のファイル・コード・文書・作り直せる生成物は調べない。.meta は素材ごとに違う GUID を持つので、比べるのは本体だけ。
[[nodiscard]] std::vector<DuplicateGroup> FindDuplicateFiles(const AuditInventory& inventory, const AssetUsage& usage,
    AuditProgress& progress, const std::stop_token& stop);

} // namespace fbzz::editor::assetaudit
