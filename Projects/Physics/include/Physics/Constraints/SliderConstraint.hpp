/// @file    SliderConstraint.hpp
/// @brief   1 軸方向の移動だけを許すプリズマティック拘束。
/// @author  Hasegawa Jin
/// @date    2026-06-08
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    class SliderConstraint : public Constraint
    {
    public:
        /// @brief 1 本の軸に沿ってだけ動けるスライダーを構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        /// @param[in] axis 移動を許す軸のワールド方向。内部で正規化する。
        FBZZ_PHYSICS_API SliderConstraint(RigidBody* bodyA,
                         RigidBody* bodyB,
                         const math::Vector3& axis);

        /// @brief 軸に直交するずれを解消し、制限が有効なら軸方向の距離を範囲へ収める。
        /// @param[in] dt 未使用。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::SLIDER; }

        /// @brief 軸方向の相対距離の許容範囲を有効にする。
        /// @param[in] minDistance 下限距離 [m]。
        /// @param[in] maxDistance 上限距離 [m]。大小が逆なら入れ替えて扱う。
        FBZZ_PHYSICS_API void SetLimits(float minDistance, float maxDistance);
        /// @brief 軸方向の距離制限を無効にする。
        FBZZ_PHYSICS_API void ClearLimits();

        math::Vector3 m_axis; ///< 相対的な移動を許すスライダー軸。
        bool  m_limitEnabled = false; ///< 軸上の可動域を上下限の内側へ制限するかどうか。
        float m_minDistance = 0.0f; ///< 軸に沿う変位の下限 [m]。
        float m_maxDistance = 0.0f; ///< 軸に沿う変位の上限 [m]。

    };
} // namespace fbzz::physics
