/// @file    MissingLod.hpp
/// @brief   LOD を持たずに置かれているメッシュを、モデルのファイルごとにまとめて三角形を数える。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include "AssetAudit.hpp"
#include <stop_token>
#include <vector>

namespace fbzz::editor::assetaudit {

class AuditInventory;
class ReferenceResolver;
struct AssetUsage;

/// @brief LOD を持たずに置かれているモデルを、置かれている三角形の多い順に並べる。
/// @param[in] inventory Assets のファイル一覧。
/// @param[in,out] resolver メッシュの参照をファイルへ引き当てる。
/// @param[in] usage TraceAssetUsage の結果。使われていないシーンや配置データに置かれた分は数えない。
/// @param[in,out] progress 進み具合の書き込み先。
/// @param[in] stop 停止要求。
/// @param[in,out] coverage 三角形を数えられなかったモデルを足す先。
/// @note モデルの中に LOD が 2 段以上あるものは挙げない。
[[nodiscard]] std::vector<ModelWithoutLod> FindModelsWithoutLod(const AuditInventory& inventory, ReferenceResolver& resolver,
    const AssetUsage& usage, AuditProgress& progress, const std::stop_token& stop, AuditCoverage& coverage);

} // namespace fbzz::editor::assetaudit
