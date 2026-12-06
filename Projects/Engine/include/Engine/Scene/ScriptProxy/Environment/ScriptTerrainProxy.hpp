/// @file    ScriptTerrainProxy.hpp
/// @brief   Script から TerrainComponent の地表を照会するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-26
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

class Script;

/// @brief 自分の GameObject の TerrainComponent への窓口。
/// @note 照会は Terrain が無い、または交差しないとき false を返し、出力を変えない。
/// @see Docs/design/terrain-layers.md
struct ScriptTerrainProxy {
    Script* script = nullptr; ///< 地形操作で実行スコープを照合する、非所有の Script 参照。

    /// @return worldXZ 鉛直線と地形三角形の最上面。欠損・穴・範囲外・無効姿勢では false、両 out 未変更。
    /// @note 非一様/負 scale と任意回転を含む world TRS を用い、初期化済み Physics collider を要求しない。
    FBZZ_ENGINE_API bool TryGetSurfaceWorld(float worldX, float worldZ, math::Vector3& position, math::Vector3& normal) const;

    /// @return 基準より下で最も近い床 [ワールド m]。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetFloorWorld(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
    /// @return 基準より上で最も近い天井。失敗時は false で出力は未変更。
    FBZZ_ENGINE_API bool TryGetCeilingWorld(const math::Vector3& reference, float maxDistance, math::Vector3& position, math::Vector3& normal) const;
};

}
