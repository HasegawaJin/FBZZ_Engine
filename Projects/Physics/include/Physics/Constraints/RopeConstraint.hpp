/// @file    RopeConstraint.hpp
/// @brief   最大距離のみを拘束するロープ制約。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    /// @brief m_maxLength 以下では何もしないため、たるみを表現できる制約。
    class RopeConstraint : public Constraint
    {
    public:
        /// @brief 最大長を超えて離れないロープ拘束を構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        /// @param[in] maxLength 両端の最大距離 [m]。
        FBZZ_PHYSICS_API RopeConstraint(RigidBody* bodyA, RigidBody* bodyB, float maxLength);

        /// @brief 距離が最大長を超えたときだけ両端を引き寄せる。
        /// @param[in] dt 未使用。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::ROPE; }

        float m_maxLength = 1.0f; ///< 両剛体の位置の間に許す最大距離 [m]。
    };
} // namespace fbzz::physics
