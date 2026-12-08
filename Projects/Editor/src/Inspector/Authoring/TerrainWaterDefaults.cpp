/// @file    TerrainWaterDefaults.cpp
/// @brief   Terrain / Water の Editor 既定アセットパス定義。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Authoring/TerrainWaterDefaults.hpp>

namespace fbzz::editor {

namespace {

constexpr const char* kDefaultTerrainLayerMaterialPaths[4] = {
    "Assets/Materials/Terrain/Layer0_Ground.mat",
    "Assets/Materials/Terrain/Layer1_Grass.mat",
    "Assets/Materials/Terrain/Layer2_Sand.mat",
    "Assets/Materials/Terrain/Layer3_Rock.mat",
};

constexpr WaterMaterialPreset kWaterMaterialPresets[] = {
    { "Ocean", "Assets/Materials/Water/Ocean.mat",
      "Open sea. Large swells and whitecaps. Strongly affected by ambient wind." },
    { "Lake",  "Assets/Materials/Water/Lake.mat",
      "Lake. Gentle ripples. Weakly affected by ambient wind." },
    { "River", "Assets/Materials/Water/River.mat",
      "River. Flows along Flow Direction and carries floating objects away." },
    { "Flat",  "Assets/Materials/Water/Flat.mat",
      "Still water with no waves (pond, pool). Unaffected by wind and currents." },
};

} // namespace

const char* DefaultTerrainLayerMaterialPath(int layerIndex)
{
    if (layerIndex < 0 || layerIndex >= 4) {
        return "";
    }
    return kDefaultTerrainLayerMaterialPaths[layerIndex];
}

const char* DefaultWaterMaterialPath()
{
    return kWaterMaterialPresets[0].path;
}

std::span<const WaterMaterialPreset> WaterMaterialPresets()
{
    return kWaterMaterialPresets;
}

} // namespace fbzz::editor
