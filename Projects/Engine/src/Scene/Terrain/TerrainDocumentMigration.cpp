/// @file    TerrainDocumentMigration.cpp
/// @brief   旧形式の .terrain (TOML) を現行形式へ書き換える。旧キーを知っているのはここだけ。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @see Docs/design/terrain-layers.md (§7 保存形式)
#include <Engine/Scene/Terrain/TerrainDocumentMigration.hpp>

#include <Core/Logger/Logger.hpp>
#include <Engine/Asset/Terrain/TerrainSplat.hpp>
#include <algorithm>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace fbzz::scene {
namespace {

/// @brief 旧読み込みが columns / rows の無い文書に使っていた既定値。
constexpr std::int64_t kOldDefaultColumns = 129;
constexpr std::int64_t kOldDefaultRows = 129;

/// @brief 地形データの表。[terrain] があればそれ、無ければ文書直下 (旧読み込みと同じ)。
toml::table& TerrainTable(toml::table& document)
{
    auto* terrain = document["terrain"].as_table();
    return terrain != nullptr ? *terrain : document;
}

const toml::table& TerrainTable(const toml::table& document)
{
    const auto* terrain = document["terrain"].as_table();
    return terrain != nullptr ? *terrain : document;
}

/// @brief 頂点数 × 4 を返す。寸法が不正 (0 以下・溢れる) なら 0。
std::size_t SplatSlotCount(const toml::table& terrain)
{
    const std::int64_t columns = terrain["columns"].value_or(kOldDefaultColumns);
    const std::int64_t rows = terrain["rows"].value_or(kOldDefaultRows);
    constexpr auto kMaxDimension = static_cast<std::int64_t>((std::numeric_limits<int>::max)());
    if (columns <= 0 || rows <= 0 || columns > kMaxDimension || rows > kMaxDimension) {
        return 0;
    }
    const auto vertices = static_cast<std::uint64_t>(columns) * static_cast<std::uint64_t>(rows);
    if (vertices > (std::numeric_limits<std::size_t>::max)() / TERRAIN_SPLAT_SLOTS) {
        return 0;
    }
    return static_cast<std::size_t>(vertices) * TERRAIN_SPLAT_SLOTS;
}

std::uint8_t ReadByte(const toml::node& node)
{
    return static_cast<std::uint8_t>(std::clamp<std::int64_t>(node.value_or(std::int64_t{ 0 }), 0, 255));
}

/// @brief 旧形式の RGBA 4 層 (R = 層 0 … A = 層 3) を正準形の splatIndices / splatWeights へ写す。
/// @return 長さが slotCount と合わなければ false。
bool ConvertRgbaSplat(toml::table& terrain, std::size_t slotCount)
{
    const auto* rgba = terrain["splatData"].as_array();
    if (slotCount == 0 || rgba == nullptr || rgba->size() != slotCount) {
        return false;
    }
    std::vector<std::uint8_t> bytes(slotCount);
    for (std::size_t i = 0; i < slotCount; ++i) {
        bytes[i] = ReadByte((*rgba)[i]);
    }

    constexpr int kLayers[TERRAIN_SPLAT_SLOTS] = { 0, 1, 2, 3 };
    toml::array indices;
    toml::array weights;
    indices.reserve(slotCount);
    weights.reserve(slotCount);
    for (std::size_t base = 0; base < slotCount; base += TERRAIN_SPLAT_SLOTS) {
        float values[TERRAIN_SPLAT_SLOTS];
        for (int i = 0; i < TERRAIN_SPLAT_SLOTS; ++i) {
            values[i] = static_cast<float>(bytes[base + static_cast<std::size_t>(i)]);
        }
        std::uint8_t outIndices[TERRAIN_SPLAT_SLOTS];
        std::uint8_t outWeights[TERRAIN_SPLAT_SLOTS];
        terrain_splat::Canonicalize(kLayers, values, TERRAIN_SPLAT_SLOTS, outIndices, outWeights);
        for (int i = 0; i < TERRAIN_SPLAT_SLOTS; ++i) {
            indices.push_back(static_cast<std::int64_t>(outIndices[i]));
            weights.push_back(static_cast<std::int64_t>(outWeights[i]));
        }
    }
    terrain.insert_or_assign("splatIndices", std::move(indices));
    terrain.insert_or_assign("splatWeights", std::move(weights));
    return true;
}

} // namespace

bool TerrainDocumentNeedsMigration(const toml::table& document)
{
    return TerrainTable(document).contains("splatData");
}

bool MigrateTerrainDocument(toml::table& document)
{
    toml::table& terrain = TerrainTable(document);
    if (!terrain.contains("splatData")) {
        return false;
    }
    if (!terrain.contains("splatIndices")) {
        if (!ConvertRgbaSplat(terrain, SplatSlotCount(terrain))) {
            FBZZ_LOG_WARN("TerrainMigration: discarded splatData because its length does not match vertex count x 4 (splat falls back to the default)");
        }
    }
    terrain.erase("splatData");

    auto* meta = document["terrain_asset"].as_table();
    if (meta == nullptr) {
        document.insert_or_assign("terrain_asset", toml::table{});
        meta = document["terrain_asset"].as_table();
    }
    meta->insert_or_assign("format_version", kTerrainDocumentVersion);
    return true;
}

} // namespace fbzz::scene
