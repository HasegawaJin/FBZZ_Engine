/// @file    DistanceConstraint.hpp
/// @brief   固定距離を保つ剛体ロッド制約。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    /// @note 2 つの剛体間距離を m_distance に保つ。伸縮しない棒の簡易表現。
    class DistanceConstraint : public Constraint
    {
    public:
        /// @brief 2 つの剛体の距離を一定に保つ拘束を構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        /// @param[in] distance 2 つの剛体の間に保つ距離 [m]。
        FBZZ_PHYSICS_API DistanceConstraint(RigidBody* bodyA, RigidBody* bodyB, float distance);

        /// @brief 両端の距離が distance になるよう逆質量比で位置を補正する。
        /// @param[in] dt 時間刻み [s]。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::DISTANCE; }

        float m_distance = 1.0f; ///< 2 つの剛体の位置を戻す基準距離 [m]。
    };
} // namespace fbzz::physics
