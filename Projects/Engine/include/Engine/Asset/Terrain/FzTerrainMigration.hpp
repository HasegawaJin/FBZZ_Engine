/// @file    FzTerrainMigration.hpp
/// @brief   旧版の .terrain バイナリ (FZTN v1) を現行版へ書き換える。旧版のレイアウトを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#pragma once
#include <Engine/Api.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace fbzz::asset {

/// @brief 先頭が FZTN の識別子か (TOML の .terrain と区別する)。
/// @note .terrain は TOML 形式とこのバイナリ形式が同じ拡張子を使う。中身の先頭 4 バイトで見分ける。
[[nodiscard]] FBZZ_ENGINE_API bool IsFzTerrainBinary(std::span<const std::uint8_t> bytes);

/// @brief FZTN バイナリが旧版 (v1) なら true。読み込み側が «未移行です» と知らせるために使う。
/// @note 読み込み側は v1 を読まない。旧版のファイルは移行ツール (asset.migrate.apply) を通すこと。
[[nodiscard]] FBZZ_ENGINE_API bool FzTerrainNeedsMigration(std::span<const std::uint8_t> bytes);

/// @brief FZTN v1 のバイト列を現行版 (FZTERRAIN_VERSION) のバイト列へ写す。
/// @param[in] bytes 旧版の FZTN。
/// @param[out] outBytes 現行版の FZTN。失敗時は空にする。
/// @return 旧版を読み切って写せたら true。旧版でない・途中で切れている・寸法が不正なら false。
/// @note v1 の密な重み (頂点 × 層数、index = 頂点 * layerCount + 層) は、上位 4 層の正準形
/// @note (splatIndices / splatWeights) へ畳む。旧読み込みと同じ畳み方なので見た目は変わらない。
/// @note v1 に無かった項目は旧読み込みの既定値で補う: 穴なし・表面形状なし・heightBlendDepth 0.2。
[[nodiscard]] FBZZ_ENGINE_API bool MigrateFzTerrain(std::span<const std::uint8_t> bytes,
                                                    std::vector<std::uint8_t>& outBytes);

} // namespace fbzz::asset
