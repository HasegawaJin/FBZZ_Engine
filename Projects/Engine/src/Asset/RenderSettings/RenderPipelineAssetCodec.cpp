/// @file    RenderPipelineAssetCodec.cpp
/// @brief   描画設定アセットの TOML 読み込み (型・版・値域の厳格な検査) と書き出し (未知の項目の保持)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "RenderPipelineAssetCodec.hpp"
#include <Core/Logger/Logger.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <cstddef>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::asset {
namespace {

/// @brief src のキーを dst へ重ねる。両方がテーブルなら再帰し、dst にしかないキー (未知の項目) は残す。
/// @param[in,out] dst 重ねられる側。
/// @param[in]     src 重ねる側。src のキーが優先される。
void MergeInto(toml::table& dst, const toml::table& src)
{
    for (auto&& [key, node] : src) {
        if (const auto* srcTable = node.as_table()) {
            if (auto* dstTable = dst[key.str()].as_table()) {
                MergeInto(*dstTable, *srcTable);
                continue;
            }
        }
        dst.insert_or_assign(key.str(), node);
    }
}

/// @brief 書き出した graph.passOverrides の各要素へ、元の項目の未知のキーを引き継がせる。
/// @param[in,out] written 書き出し済みのテーブル。graph.passOverrides を置き換える。
/// @param[in]     base    保持していた元の文書。
/// @param[in]     originalIndices 要素ごとの元の添字。新規項目は NO_REMOVE。
/// @note 元の項目の name が書き出す name と一致する場合だけ引き継ぐ。名前を変えた項目や別パスの項目へは混ぜない。
void InheritPassOverrideFields(toml::table& written, toml::table& base, const std::vector<size_t>& originalIndices)
{
    auto* graph = written["graph"].as_table();
    auto* fresh = graph ? (*graph)["passOverrides"].as_array() : nullptr;
    if (!fresh) {
        return;
    }
    const auto* oldEntries = base["graph"]["passOverrides"].as_array();
    toml::array merged;
    for (size_t i = 0; i < fresh->size(); ++i) {
        const auto* writtenEntry = (*fresh)[i].as_table();
        if (!writtenEntry) {
            continue;
        }
        toml::table entry = *writtenEntry;
        const size_t original = i < originalIndices.size() ? originalIndices[i] : scene::IReflector::NO_REMOVE;
        if (oldEntries && original < oldEntries->size()) {
            const auto* old = (*oldEntries)[original].as_table();
            if (old && (*old)["name"].value_or(std::string{}) == entry["name"].value_or(std::string{})) {
                toml::table inherited = *old;
                MergeInto(inherited, entry);
                entry = std::move(inherited);
            }
        }
        merged.push_back(std::move(entry));
    }
    graph->insert_or_assign("passOverrides", std::move(merged));
}

} // namespace

bool RenderPipelineAssetCodec::Load(const toml::table& table, RenderPipelineAsset& out)
{
    const auto* type = table["type"].as_string();
    const auto* version = table["schemaVersion"].as_integer();
    if (!type || type->get() != RenderPipelineAsset::TYPE_NAME || !version
        || version->get() != RenderPipelineAsset::SCHEMA_VERSION) {
        return false;
    }

    // 既定値から始めた別のアセットへ読み、型違い・未知の名前・値域外のいずれかがあれば out を変えずに拒否する。
    RenderPipelineAsset parsed;
    util::TomlReadReflector reader(table);
    reader.SetRecordTypeMismatches(true);
    parsed.Reflect(reader);
    if (!reader.TypeMismatches().empty()) {
        for (const std::string& mismatch : reader.TypeMismatches()) {
            FBZZ_LOG_WARN("RenderPipelineAsset: %s", mismatch.c_str());
        }
        return false;
    }
    if (!IsRenderSettingsValid(parsed.m_settings)) {
        return false;
    }
    std::ostringstream preserved;
    preserved << table;
    std::vector<size_t> preservedPassIndices(parsed.m_settings.graph.passOverrides.size());
    for (size_t i = 0; i < preservedPassIndices.size(); ++i) {
        preservedPassIndices[i] = i;
    }
    out.m_settings = std::move(parsed.m_settings);
    out.m_preservedToml = preserved.str();
    out.m_preservedPassIndices = std::move(preservedPassIndices);
    return true;
}

bool RenderPipelineAssetCodec::Save(const RenderPipelineAsset& asset, toml::table& out)
{
    if (!IsRenderSettingsValid(asset.m_settings)) {
        return false;
    }
    toml::table table;
    if (!asset.m_preservedToml.empty()) {
        auto original = toml::parse(asset.m_preservedToml);
        if (!original) {
            return false;
        }
        table = std::move(original.table());
    }

    // Reflect は非 const のため、保存する値の複製を書き出す。
    RenderPipelineAsset source;
    source.m_settings = asset.m_settings;
    source.m_preservedPassIndices = asset.m_preservedPassIndices;
    toml::table written;
    util::TomlWriteReflector writer(written);
    source.Reflect(writer);
    InheritPassOverrideFields(written, table, asset.m_preservedPassIndices);
    table.insert_or_assign("type", RenderPipelineAsset::TYPE_NAME);
    MergeInto(table, written);
    out = std::move(table);
    return true;
}

} // namespace fbzz::asset
