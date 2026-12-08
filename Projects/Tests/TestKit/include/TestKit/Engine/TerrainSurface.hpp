/// @file    TerrainSurface.hpp
/// @brief   テストが地形の追加面を、本番の読み込みと同じ検証と再構築要求で差し替えるための呼び出し口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Asset/Terrain/TerrainSurfaceGeometry.hpp>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::testkit {

/// @brief 追加面の配列を検証して差し替え、描画・コライダー・水面境界の再構築を要求する。
/// @param[in,out] terrain 追加面を差し替える地形。
/// @param[in] positions 地形ローカルの頂点座標。
/// @param[in] indices 三角形を 3 要素ずつ指定する添字列。
/// @param[in] material 追加面を上書きする .mat のパス。空なら地形レイヤーを使う。
/// @return 形状が不正なら false。その場合 terrain は変更しない。空の配列は追加面を削除する。
inline bool SetTerrainSurfaceGeometry(scene::TerrainComponent& terrain, std::vector<math::Vector3> positions,
    std::vector<uint32_t> indices, std::string material = {})
{
    if (!scene::IsValidTerrainSurfaceGeometry(positions, indices)) {
        return false;
    }
    terrain.surfacePositions = std::move(positions);
    terrain.surfaceIndices = std::move(indices);
    terrain.surfaceMaterial = std::move(material);
    terrain.RequestSurfaceRebuild();
    return true;
}

} // namespace fbzz::testkit
