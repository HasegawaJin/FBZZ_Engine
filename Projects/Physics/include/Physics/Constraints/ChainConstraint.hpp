/// @file    ChainConstraint.hpp
/// @brief   複数剛体を固定距離でつなぐ鎖制約。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>
#include <vector>

namespace fbzz::physics
{
    /// @note 隣接ボディ同士の距離を反復補正する。布やロープの簡易表現用。
    class ChainConstraint : public Constraint
    {
    public:
        /// @brief 剛体の列を一定間隔でつなぐ鎖を構築する。
        /// @param[in] bodies 鎖をたどる順に並べた剛体。
        /// @param[in] segmentLength 隣接する剛体間に保つ距離 [m]。
        /// @param[in] solverIterations 位置拘束を解き直す回数。
        FBZZ_PHYSICS_API ChainConstraint(std::vector<RigidBody*> bodies, float segmentLength, int solverIterations = 4);

        /// @brief 位置制約として解くため、力の段階では何もしない。
        /// @param[in] dt 未使用。
        void ApplyForce(float /*dt*/) override {}
        /// @brief 隣接する剛体の距離を segmentLength へ近づける。
        /// @param[in] dt 時間刻み [s]。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::CHAIN; }

        /// @return 鎖をたどる順に並んだ剛体。
        const std::vector<RigidBody*>& GetBodies() const { return m_bodies; }

        /// @note 公開する理由: 他の制約 (m_distance / m_maxLength / m_stiffness) と同じく張ったあとに
        /// @note 調整する値。連なりだけは並びの整合が要るので private に残す。
        float m_segmentLength = 1.0f; ///< 鎖で隣接する剛体間に保つ基準距離 [m]。
        int m_solverIterations = 4; ///< 鎖の位置拘束を解き直す回数。

    private:
        std::vector<RigidBody*> m_bodies; ///< 鎖をたどる順に並んだ剛体の非所有参照。
    };
} // namespace fbzz::physics
