/// @file    MeshPlacement.hpp
/// @brief   シーン・プレハブ・配置データから、LOD を持たずに置かれているメッシュを拾う。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Engine/Asset/Registry/AssetKind.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::editor::assetrefs {
struct StoredDocument;
}

namespace fbzz::editor::assetaudit {

/// @brief LOD を持たずに置かれているメッシュ 1 種類。
struct MeshPlacement {
    std::size_t owner = 0; ///< 置いているファイルの、AuditInventory::Files の添字。
    std::string mesh; ///< 書かれていたメッシュの参照。サブアセットの番号を含む。
    bool wholeModel = false; ///< 番号に関係なくモデルの全てのメッシュを描くなら true。
    std::uint64_t count = 0; ///< このファイルが置いている数。
};

/// @brief メッシュを置く種別のファイルか。
[[nodiscard]] bool HoldsMeshPlacements(asset::AssetKind kind);

/// @brief LOD を持たずに置かれているメッシュを拾う。
/// @param[in] document ファイルを読んだ結果。
/// @param[in] kind ファイルの種別。HoldsMeshPlacements が true になるもの。
/// @param[in] owner 結果に入れる、ファイルの添字。
/// @param[in,out] placements 見つけたメッシュを末尾へ足す。同じメッシュは 1 つにまとめて数える。
/// @note 2 段以上の LODGroup に登録された描画個体と、2 段以上の LOD を持つ配置データは、LOD があるとみなして拾わない。1 段でも、小さくなったら描かない設定の LODGroup は拾わない。
void CollectMeshPlacements(const assetrefs::StoredDocument& document, asset::AssetKind kind, std::size_t owner,
    std::vector<MeshPlacement>& placements);

} // namespace fbzz::editor::assetaudit
