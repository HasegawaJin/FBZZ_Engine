/// @file    AssetMetaMigration.hpp
/// @brief   旧形式のアセットサイドカー (.meta) の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Engine/Api.hpp>

#include <toml++/toml.hpp>

namespace fbzz::asset {

/// @brief .meta が旧形式なら true。
/// @note 検出するもの: FBX の import 記録 [cache] (旧: .meta へ焼いていた source_hash / settings_hash)。
/// @note 記録は Library の ImportCacheStore へ移った。読み込み側は [cache] を読まない。
[[nodiscard]] FBZZ_ENGINE_API bool AssetMetaNeedsMigration(const toml::table& meta);

/// @brief .meta を現行形式へ書き換える (冪等)。
/// @param[in,out] meta 書き換える .meta 文書。guid と import 設定には触れない。
/// @return 文書を変更したら true。
/// @note [cache] は原本のパス・更新時刻から作った指紋で、別のマシンや clone では一致しない再生成可能な記録。
/// @note 移し替えず取り除く。該当の FBX は次の import 判定で一度だけ焼き直され、新しい記録が Library に残る。
FBZZ_ENGINE_API bool MigrateAssetMeta(toml::table& meta);

} // namespace fbzz::asset
