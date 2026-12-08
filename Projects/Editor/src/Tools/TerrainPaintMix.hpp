/// @file    TerrainPaintMix.hpp
/// @brief   地形ペイントの素材配合とブラシ条件を保存・再利用する。
/// @author  Hasegawa Jin
/// @date    2026-11-05
#pragma once
#include "TerrainScatter.hpp"

namespace fbzz::editor {
struct TerrainPaintMixSource {
    std::string reference; ///< 配合する素材の参照。
    float weight = 100.0f; ///< 配合の重み。素材同士の比で使う。
};
struct TerrainPaintMix {
    std::string name; ///< 配合の名前。
    std::vector<TerrainPaintMixSource> sources; ///< 配合する素材。
    TerrainScatterSettings settings; ///< 散布の設定。
    float radius = 5.0f; ///< ブラシの半径 [m]。
    bool avoidWater = true; ///< 水際を避けるか。
    bool avoidPaths = true; ///< 道を避けるか。
    int excludedLayer = -1; ///< 置かないスプラット層。-1 で指定なし。
    std::vector<std::string> excludedMaterials; ///< 置かない材質の名前。
    float feather = 0.0f; ///< ブラシの縁をぼかす幅。半径に対する割合 [0,1]。
};
/// @return 不正な条件・未知形式・書込失敗は false。読込失敗時は out を変更しない。
[[nodiscard]] bool SaveTerrainPaintMix(const std::string& path, const TerrainPaintMix& mix);
[[nodiscard]] bool LoadTerrainPaintMix(const std::string& path, TerrainPaintMix& out);
void RegisterTerrainPaintMixOperators(OperatorRegistry& registry);
} // namespace fbzz::editor
