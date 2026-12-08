/// @file    MaterialDocumentMigration.hpp
/// @brief   旧形式のマテリアル (.mat) の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/fiber-rendering.md (内部名と保存キーの互換性)
#pragma once
#include <Engine/Api.hpp>

#include <toml++/toml.hpp>

namespace fbzz::asset {

/// @brief .mat が旧形式なら true。
/// @note 検出するもの: [params] の grassShading (現行は planarShading。照明モデルの選択を用途名から分離した)。
/// @note 読み込み側は grassShading を読まない。旧形式の文書は移行ツール (asset.migrate.apply) を通すこと。
[[nodiscard]] FBZZ_ENGINE_API bool MaterialDocumentNeedsMigration(const toml::table& document);

/// @brief .mat を現行形式へ書き換える (冪等)。
/// @param[in,out] document 書き換える .mat 文書。[params] の grassShading 以外には触れない。
/// @return 文書を変更したら true。
/// @note grassShading は planarShading へ改名する (値は同じ。整数でも浮動小数でもそのまま移す)。
/// @note planarShading が既にあれば、そちらを残して grassShading だけを捨てる。旧読み込みも新キーを優先していた。
FBZZ_ENGINE_API bool MigrateMaterialDocument(toml::table& document);

} // namespace fbzz::asset
