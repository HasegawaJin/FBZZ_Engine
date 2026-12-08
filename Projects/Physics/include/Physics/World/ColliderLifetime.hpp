/// @file    ColliderLifetime.hpp
/// @brief   コライダー登録が借用する形状と剛体の寿命を照合する弱参照の組。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once
#include <Physics/Collision/BroadPhase/CollisionPair.hpp>
#include <memory>

namespace fbzz::physics {

/// @note 外部所有の形状・剛体を借用する登録が、相手の破棄を検知するために持つ。
struct ColliderLifetime {
    std::weak_ptr<const void> shape; ///< コライダー本体の寿命を照合する弱参照。
    std::weak_ptr<const void> body; ///< 紐づいた剛体の寿命を照合する弱参照。
    /// @return 形状が生存し、剛体を持つ登録ならその剛体も生存しているとき true。
    [[nodiscard]] bool IsAlive(const ColliderInstance& instance) const
    { return !shape.expired() && (!instance.body || !body.expired()); }
};

} /// @note namespace fbzz::physics
