/// @file    SpringConstraint.hpp
/// @brief   Hooke 則バネ制約。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    /// @brief 位置補正ではなく力として解くため、揺れや減衰を含む柔らかい接続に使う Hooke 則バネ。
    class SpringConstraint : public Constraint
    {
    public:
        /// @brief 2 つの剛体をつなぐバネとダンパーを構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        /// @param[in] restLength 力が 0 になる自然長 [m]。
        /// @param[in] stiffness バネ定数。
        /// @param[in] damping 相対速度に比例する減衰係数。
        FBZZ_PHYSICS_API SpringConstraint(RigidBody* bodyA,
                         RigidBody* bodyB,
                         float restLength,
                         float stiffness,
                         float damping);

        /// @brief 伸びと相対速度に応じたバネ力を両端へ加える。
        /// @param[in] dt 未使用。
        FBZZ_PHYSICS_API void ApplyForce(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::SPRING; }

        float m_restLength = 1.0f; ///< 両剛体のばねの無負荷時の長さ [m]。
        float m_stiffness = 10.0f; ///< ばねの変位から力を求めるばね定数 [N/m]。
        float m_damping = 0.5f; ///< 両剛体の相対速度を減衰させる係数 [N·s/m]。
    };
} // namespace fbzz::physics
