/// @file    AssetMetaMigration.cpp
/// @brief   旧形式のアセットサイドカー (.meta) の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#include <Engine/Asset/References/AssetMetaMigration.hpp>

namespace fbzz::asset {

bool AssetMetaNeedsMigration(const toml::table& meta)
{
    return meta.contains("cache");
}

bool MigrateAssetMeta(toml::table& meta)
{
    return meta.erase("cache") > 0;
}

} // namespace fbzz::asset
