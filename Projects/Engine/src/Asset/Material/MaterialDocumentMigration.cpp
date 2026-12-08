/// @file    MaterialDocumentMigration.cpp
/// @brief   旧形式のマテリアル (.mat) の TOML 文書を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/fiber-rendering.md (内部名と保存キーの互換性)
#include <Engine/Asset/Material/MaterialDocumentMigration.hpp>

#include <type_traits>

namespace fbzz::asset {
namespace {

constexpr const char* kOldShadingKey = "grassShading";
constexpr const char* kShadingKey = "planarShading";

} // namespace

bool MaterialDocumentNeedsMigration(const toml::table& document)
{
    const auto* params = document["params"].as_table();
    return params != nullptr && params->contains(kOldShadingKey);
}

bool MigrateMaterialDocument(toml::table& document)
{
    auto* params = document["params"].as_table();
    if (params == nullptr || !params->contains(kOldShadingKey)) {
        return false;
    }
    if (params->contains(kShadingKey)) {
        params->erase(kOldShadingKey);
        return true;
    }
    // 値の型 (整数 / 浮動小数 / 配列) を変えないよう、同じ型のまま新しいキーへ写す。
    params->get(kOldShadingKey)->visit([&](const auto& node) {
        using NodeType = std::remove_cvref_t<decltype(node)>;
        if constexpr (toml::is_array<NodeType> || toml::is_table<NodeType>) {
            params->insert_or_assign(kShadingKey, NodeType(node));
        } else {
            params->insert_or_assign(kShadingKey, node.get());
        }
    });
    params->erase(kOldShadingKey);
    return true;
}

} // namespace fbzz::asset
