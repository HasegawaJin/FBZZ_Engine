/// @file    TerrainRaycast.hpp
/// @brief   レイと地形の高さ場の交差判定。穴のセルは交差しない。
/// @author  Hasegawa Jin
/// @date    2026-12-07
/// @note ブラシの当たり判定と Scene View のクリックピッキングが同じ判定を使う。ImGui には依存しない。
#pragma once
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Hierarchy/Transform.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Math/Geometry/Ray.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::editor {

/// @brief DDA + 二分探索でレイと 1 つの地形の交差を求める。穴のセルの交差は飛ばして次を探す。
/// @param[in] ray ワールド座標のレイ。
/// @param[in] terrain 判定する地形。格子や高さ配列が不正なら当たらない。
/// @param[in] tf 地形の Transform。ワールド行列の逆変換でレイをローカルへ移す。
/// @param[out] outLocalHit テレインローカル座標の交点。当たらなければ変更しない。
/// @return 当たったら true。
/// @see https://www.cse.yorku.ca/~amana/research/grid.pdf Amanatides/Woo, A Fast Voxel Traversal Algorithm for Ray Tracing.
bool RaycastTerrainHeightfield(const math::Ray&               ray,
                               const scene::TerrainComponent& terrain,
                               const scene::Transform&        tf,
                               math::Vector3&                 outLocalHit);

/// @brief シーン内の有効な全地形のうち、レイの始点に最も近い交点を求める。
/// @param[in] ray ワールド座標のレイ。
/// @param[out] outHitWorld 交点のワールド座標。当たらなければ変更しない。
/// @param[out] outGO 当たった地形の GO。当たらなければ変更しない。
/// @return 当たったら true。
bool RaycastTerrainScene(scene::Scene&       scene,
                         const math::Ray&    ray,
                         math::Vector3&      outHitWorld,
                         scene::GameObject*& outGO);

} // namespace fbzz::editor
