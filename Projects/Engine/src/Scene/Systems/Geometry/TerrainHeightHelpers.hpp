/// @file    TerrainHeightHelpers.hpp
/// @brief   描画と衝突が共有する整数格子の高さ加算。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::scene {
struct TerrainComponent;
struct TerrainGridComponent;
class Scene;
}
namespace fbzz::scene::terrain_height_detail {

/// @pre heightData が空でなければ rows * columns の格子を保持していること。
/// @return 欠損・範囲外は false、sum/count は未変更。成功時は高さを加算し count を 1 増やす。
/// @note x/z は整数格子座標。クランプ・補間・隣接地形の探索は行わない。
FBZZ_ENGINE_API bool TryAddTerrainHeightSample(const TerrainComponent* terrain, int x, int z,
                                float& sum, int& count);

/// @brief 境界の高さを平均するために保持する、隣接する地形タイル 8 方向。
struct TerrainNeighbors {
    const TerrainComponent* north = nullptr;
    const TerrainComponent* south = nullptr;
    const TerrainComponent* west  = nullptr;
    const TerrainComponent* east  = nullptr;
    const TerrainComponent* northWest = nullptr;
    const TerrainComponent* northEast = nullptr;
    const TerrainComponent* southWest = nullptr;
    const TerrainComponent* southEast = nullptr;
};

/// @brief 隣接タイルとの継ぎ目の頂点を平均した高さ (ワールド高さ) を返す。描画と衝突が共有する。
/// @param[in] terrain 対象のタイル。
/// @param[in] neighbors 隣接タイル。
/// @param[in] x 整数格子の列。範囲外 (継ぎ目の外周) も受ける。
/// @param[in] z 整数格子の行。範囲外も受ける。
[[nodiscard]] float SampleStitchedTerrainHeight(const TerrainComponent& terrain, const TerrainNeighbors& neighbors,
                                                int x, int z);

/// @brief 親ごと無効化された Grid は使わず、有効な最初の TerrainGrid を返す。無ければ nullptr。
[[nodiscard]] const TerrainGridComponent* FindActiveTerrainGrid(Scene& scene);

/// @brief Grid のセル (gridX, gridZ) の周囲 8 方向にある有効な Terrain を引く。
[[nodiscard]] TerrainNeighbors ResolveTerrainNeighborTiles(Scene& scene, const TerrainGridComponent& grid,
                                                           int gridX, int gridZ);

}
