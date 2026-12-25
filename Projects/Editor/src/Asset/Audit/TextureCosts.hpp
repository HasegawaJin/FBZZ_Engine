/// @file    TextureCosts.hpp
/// @brief   配布するテクスチャが GPU で使う量を求める。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include "AssetAudit.hpp"
#include <stop_token>
#include <vector>

namespace fbzz::editor::assetaudit {

class AuditInventory;
struct AssetUsage;

/// @brief 配布するテクスチャを、GPU で使う量の多い順に並べる。
/// @param[in] inventory Assets のファイル一覧。
/// @param[in] usage TraceAssetUsage の結果。それぞれのテクスチャが使われているかを結果に添える。
/// @param[in,out] progress 進み具合の書き込み先。
/// @param[in] stop 停止要求。
/// @param[in,out] coverage 大きさを調べられなかった画像を足す先。
/// @note 量は、今の取り込み設定で全てのミップを載せたときの見積もり。.hdr と .exr は環境光を焼く元で、ゲームでは読まないので調べない。
[[nodiscard]] std::vector<TextureCost> MeasureTextures(const AuditInventory& inventory, const AssetUsage& usage,
    AuditProgress& progress, const std::stop_token& stop, AuditCoverage& coverage);

} // namespace fbzz::editor::assetaudit
