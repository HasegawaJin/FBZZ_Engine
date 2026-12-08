/// @file    FixedConstraint.hpp
/// @brief   2 つの剛体の相対位置・相対回転を固定する溶接拘束。
/// @author  Hasegawa Jin
/// @date    2026-06-08
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    class FixedConstraint : public Constraint
    {
    public:
        /// @brief 2 つの剛体の相対位置と姿勢を固定する拘束を構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        FBZZ_PHYSICS_API FixedConstraint(RigidBody* bodyA, RigidBody* bodyB);

        /// @brief 構築時の相対配置へ戻すよう位置と姿勢を補正する。
        /// @param[in] dt 時間刻み [s]。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::FIXED; }

    private:
        math::Vector3    m_localOffsetA; ///< A のローカル空間での B の初期位置 [m]。
        math::Quaternion m_relativeRotation; ///< A から見た B の初期相対姿勢。
    };
} // namespace fbzz::physics
