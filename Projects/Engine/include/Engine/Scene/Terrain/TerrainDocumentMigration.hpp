/// @file    TerrainDocumentMigration.hpp
/// @brief   旧形式の .terrain (TOML) を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>
#include <toml++/toml.hpp>

namespace fbzz::scene {

/// @brief .terrain の現行版。TerrainAssetSerializer が [terrain_asset] format_version として書く。
/// @note 版の履歴:
/// @note 1 = 頂点ごとの RGBA 4 層 (splatData)。R = 層 0 … A = 層 3。
/// @note 2 = 可変層 (splatIndices / splatWeights) と穴 (holes)。
/// @note 3 = 現行。地形の表面形状 (surfacePositions / surfaceIndices / surfaceMaterial) を持てる。
inline constexpr std::int64_t kTerrainDocumentVersion = 3;

/// @brief 文書が旧形式 (splatData を持つ) なら true。読み込み側が «未移行です» と知らせるために使う。
/// @note 読み込み側は旧キーを読まない。旧形式の文書は移行ツール (asset.migrate.apply) を通すこと。
/// @param[in] document .terrain の TOML 文書。地形データは [terrain] 表、無ければ文書直下から読む。
[[nodiscard]] FBZZ_ENGINE_API bool TerrainDocumentNeedsMigration(const toml::table& document);

/// @brief 文書を現行形式へ書き換える (冪等)。
/// @param[in,out] document 書き換える文書。splatData は取り除き、format_version を現行へ揃える。
/// @return 文書を変更したら true。
/// @note splatData (頂点 × RGBA) は splatIndices / splatWeights へ写す。見た目は変わらない (正準形へ畳む)。
/// @note 長さが頂点数 × 4 に合わない splatData は写せないので捨てる。旧読み込みも同じ文書を既定のスプラット
/// @note (全頂点が層 0) として読んでいた。splatIndices が既にあれば、そちらを残して splatData だけを捨てる。
FBZZ_ENGINE_API bool MigrateTerrainDocument(toml::table& document);

} // namespace fbzz::scene
