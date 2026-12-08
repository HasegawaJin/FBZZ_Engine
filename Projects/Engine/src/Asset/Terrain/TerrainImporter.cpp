/// @file    TerrainImporter.cpp
/// @brief   .terrain バイナリ → TerrainAsset デシリアライザ。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Asset/Terrain/TerrainImporter.hpp>

namespace fbzz::asset {

/// @note 読み取りは FzTerrainSerializer::Load の 1 か所だけが持つ。旧版 (v1) は読まず、移行ツール (FzTerrainMigration) が現行版へ書き換える。
std::unique_ptr<TerrainAsset> TerrainImporter::Import(
    const std::string&         absPath,
    renderer::ResourceManager* /*resources*/)
{
    auto terrain = std::make_unique<TerrainAsset>();
    if (!FzTerrainSerializer{}.Load(absPath, *terrain)) {
        return nullptr;
    }
    return terrain;
}

} // namespace fbzz::asset
