/// @file    TerrainHeightHelpers.cpp
/// @brief   Terrain の整数格子から高さを一度だけ累積する。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "TerrainHeightHelpers.hpp"
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainGridComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <algorithm>
#include <cstddef>

namespace fbzz::scene::terrain_height_detail {

namespace {

/// @brief 隣接タイルが接する辺。NONE はその軸では接しない。
enum class TileEdge { NONE, LOW, HIGH };

/// @brief 隣接タイル 1 方向分の、メンバーと接する辺。
struct NeighborLink {
    const TerrainComponent* TerrainNeighbors::* tile; ///< 隣接タイルを持つメンバー。
    TileEdge edgeX; ///< 列方向で接する辺。
    TileEdge edgeZ; ///< 行方向で接する辺。
};

/// @note 加算の順序は浮動小数の和に効くため、西・東・北・南・北西・北東・南西・南東の順を保つ。
constexpr NeighborLink NEIGHBOR_LINKS[] = {
    { &TerrainNeighbors::west, TileEdge::LOW, TileEdge::NONE },
    { &TerrainNeighbors::east, TileEdge::HIGH, TileEdge::NONE },
    { &TerrainNeighbors::north, TileEdge::NONE, TileEdge::LOW },
    { &TerrainNeighbors::south, TileEdge::NONE, TileEdge::HIGH },
    { &TerrainNeighbors::northWest, TileEdge::LOW, TileEdge::LOW },
    { &TerrainNeighbors::northEast, TileEdge::HIGH, TileEdge::LOW },
    { &TerrainNeighbors::southWest, TileEdge::LOW, TileEdge::HIGH },
    { &TerrainNeighbors::southEast, TileEdge::HIGH, TileEdge::HIGH },
};

/// @brief value が edge の辺に乗っているか (NONE は常に真)。
bool IsOnEdge(TileEdge edge, int value, int size)
{
    if (edge == TileEdge::LOW) {
        return value <= 0;
    }
    if (edge == TileEdge::HIGH) {
        return value >= size - 1;
    }
    return true;
}

/// @brief 自タイルの格子座標を隣接タイル内の座標へ写す。
int ToNeighborCoordinate(TileEdge edge, int value, int ownSize, int neighborSize)
{
    if (edge == TileEdge::LOW) {
        return neighborSize - 1 + value;
    }
    if (edge == TileEdge::HIGH) {
        return value - (ownSize - 1);
    }
    return value;
}

} // namespace

bool TryAddTerrainHeightSample(const TerrainComponent* terrain, int x, int z,
                                float& sum, int& count)
{
    if (!terrain || terrain->heightData.empty()) {
        return false;
    }
    if (x < 0 || x >= terrain->columns || z < 0 || z >= terrain->rows) {
        return false;
    }
    const size_t idx = static_cast<size_t>(z) * static_cast<size_t>(terrain->columns)
                     + static_cast<size_t>(x);
    sum += terrain->heightData[idx] * terrain->maxHeight;
    ++count;
    return true;
}

float SampleStitchedTerrainHeight(const TerrainComponent& terrain, const TerrainNeighbors& neighbors, int x, int z)
{
    // TerrainGrid の境界では複数 Terrain が同じワールド頂点を持つ。共有頂点を平均し、
    // 保存データを破壊せずに隙間を隠す。角は最大 4 Terrain が交差するため斜め隣接も含める。
    float sum = 0.0f;
    int count = 0;
    TryAddTerrainHeightSample(&terrain, x, z, sum, count);
    for (const NeighborLink& link : NEIGHBOR_LINKS) {
        const TerrainComponent* neighbor = neighbors.*link.tile;
        if (!neighbor || !IsOnEdge(link.edgeX, x, terrain.columns) || !IsOnEdge(link.edgeZ, z, terrain.rows)) {
            continue;
        }
        TryAddTerrainHeightSample(neighbor,
                                  ToNeighborCoordinate(link.edgeX, x, terrain.columns, neighbor->columns),
                                  ToNeighborCoordinate(link.edgeZ, z, terrain.rows, neighbor->rows),
                                  sum, count);
    }
    if (count > 0) {
        return sum / static_cast<float>(count);
    }

    const int clampedX = std::clamp(x, 0, terrain.columns - 1);
    const int clampedZ = std::clamp(z, 0, terrain.rows - 1);
    const size_t index = static_cast<size_t>(clampedZ) * static_cast<size_t>(terrain.columns)
                       + static_cast<size_t>(clampedX);
    return terrain.heightData[index] * terrain.maxHeight;
}

const TerrainGridComponent* FindActiveTerrainGrid(Scene& scene)
{
    for (const EntityID gridId : scene.GetEntities<TerrainGridComponent>()) {
        const GameObject* gridObject = scene.GetGameObject(gridId);
        if (!gridObject || !gridObject->activeInHierarchy()) {
            continue;
        }
        return scene.GetComponent<TerrainGridComponent>(gridId);
    }
    return nullptr;
}

TerrainNeighbors ResolveTerrainNeighborTiles(Scene& scene, const TerrainGridComponent& grid, int gridX, int gridZ)
{
    const auto resolveNeighbor = [&](int neighborX, int neighborZ) -> const TerrainComponent* {
        const EntityID neighbor = grid.GetCell(neighborX, neighborZ);
        if (!scene.IsValid(neighbor)) {
            return nullptr;
        }
        return scene.GetComponent<TerrainComponent>(neighbor);
    };

    TerrainNeighbors neighbors;
    neighbors.north     = resolveNeighbor(gridX,     gridZ - 1);
    neighbors.south     = resolveNeighbor(gridX,     gridZ + 1);
    neighbors.west      = resolveNeighbor(gridX - 1, gridZ);
    neighbors.east      = resolveNeighbor(gridX + 1, gridZ);
    neighbors.northWest = resolveNeighbor(gridX - 1, gridZ - 1);
    neighbors.northEast = resolveNeighbor(gridX + 1, gridZ - 1);
    neighbors.southWest = resolveNeighbor(gridX - 1, gridZ + 1);
    neighbors.southEast = resolveNeighbor(gridX + 1, gridZ + 1);
    return neighbors;
}

}
