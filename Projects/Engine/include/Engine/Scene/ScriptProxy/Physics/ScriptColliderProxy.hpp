/// @file    ScriptColliderProxy.hpp
/// @brief   Script 向けに ColliderComponent のワールド AABB を求める。
/// @author  Hasegawa Jin
/// @date    2026-06-26
#pragma once
#include <Engine/Api.hpp>

#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

class Script;
class GameObject;

/// @brief Script 向けに ColliderComponent のワールド AABB を求める。
struct ScriptColliderProxy {
    Script* script = nullptr; ///< コライダー操作で実行スコープを照合する、非所有の Script 参照。

    /// @note プリミティブ形状のワールド AABB。無効状態も含め、同一オブジェクトの形状を統合する。
    /// @note 回転・中心・負スケールを反映する。対象不在・未対応は false、出力は未変更。
    /// @note 物理実体は変更しない。Transform の world 値が更新済みであること。
    [[nodiscard]] FBZZ_ENGINE_API static bool TryGetPrimitiveWorldBounds(GameObject* object,
        math::Vector3& outMin, math::Vector3& outMax);
};

} // namespace fbzz::scene
