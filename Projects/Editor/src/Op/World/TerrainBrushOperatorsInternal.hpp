/// @file    TerrainBrushOperatorsInternal.hpp
/// @brief   地形のブラシ編集 Operator の登録関数と、ブラシ範囲の Terrain 列挙。Op 層の内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

#include <string>
#include <vector>

namespace fbzz::editor {

class OperatorRegistry;

/// @brief terrain.sculpt / terrain.paint / terrain.ramp / terrain.hole / terrain.set_layer_material を登録する。
/// @param[in,out] registry 登録先のレジストリー。
/// @note RegisterTerrainOperators が呼ぶ。AI バスの対応表も、登録簿が結線されていない文脈で同じ関数を使う。
void RegisterTerrainBrushOperators(OperatorRegistry& registry);

/// @brief ワールド座標のブラシ中心に重なる Terrain 1 枚。
struct TerrainHit {
    scene::GameObject*       go = nullptr; ///< 重なった地形のオブジェクト。所有しない。
    scene::TerrainComponent* terrain = nullptr; ///< 重なった地形コンポーネント。所有しない。
    math::Vector3            local;   ///< Terrain ローカル座標へ変換したブラシ中心
};

/// @brief ワールド座標のブラシ中心に対して、重なる有効な Terrain を列挙する。
/// @param[in] activeScene 探すシーン。
/// @param[in] worldCenter ブラシ中心 (ワールド座標)。
/// @param[in] radius      ブラシ半径。負の値は 0 として扱う (半径 0 の照会でも矩形内なら拾う)。
/// @param[in] restrictToNodeId 空でなければこの instanceId の Terrain だけを対象にする。
[[nodiscard]] std::vector<TerrainHit> CollectTerrainsUnderBrush(scene::Scene& activeScene, const math::Vector3& worldCenter,
                                                                float radius, const std::string& restrictToNodeId);

} // namespace fbzz::editor
