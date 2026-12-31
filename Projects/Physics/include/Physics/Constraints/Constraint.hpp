/// @file    Constraint.hpp
/// @brief   剛体間制約の基底クラス。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Dynamics/RigidBody.hpp>

namespace fbzz::physics
{
    enum class ConstraintType
    {
        DISTANCE,
        SPRING,
        ROPE,
        CHAIN,
        HINGE,
        FIXED,
        SLIDER
    };

    /// @note World が unique_ptr で寿命を管理し、制約対象の RigidBody は非所有ポインタで参照する。
    class Constraint
    {
    public:
        /// @brief 2 つの剛体を結ぶ拘束の基底を構築する。
        /// @param[in] bodyA 拘束の一端の剛体。nullptr の間は拘束が何もしない。
        /// @param[in] bodyB 拘束のもう一端の剛体。nullptr の間は拘束が何もしない。
        FBZZ_PHYSICS_API Constraint(RigidBody* bodyA, RigidBody* bodyB);
        virtual ~Constraint() = default;

        /// @brief 積分前に力ベースの拘束力を剛体へ加える。
        /// @param[in] dt 時間刻み [s]。
        /// @note バネのような力ベース制約は積分前に ApplyForce() で処理する。
        virtual void ApplyForce(float /*dt*/) {}
        /// @brief 積分後に位置ベースの拘束で剛体の位置と姿勢を補正する。
        /// @param[in] dt 時間刻み [s]。
        /// @note ロープやヒンジのような位置ベース制約は積分後に SolvePosition() で補正する。
        virtual void SolvePosition(float /*dt*/) {}
        /// @brief 拘束の種別を返す。
        /// @return 派生クラスが表す ConstraintType。
        virtual ConstraintType GetType() const = 0;

        /// @return 一端 A の剛体。固定点なら nullptr。
        RigidBody* GetBodyA() const { return m_bodyA; }
        /// @return もう一端 B の剛体。固定点なら nullptr。
        RigidBody* GetBodyB() const { return m_bodyB; }

    private:
        friend class World;
        friend class ConstraintRegistry;
        /// @brief 両端の剛体がまだ登録されたままか調べる。
        /// @return nullptr の端を除き、すべての剛体が有効なら true。
        [[nodiscard]] bool HasLiveBodies() const
        {
            return (!m_bodyA || !m_bodyALifetime.expired()) && (!m_bodyB || !m_bodyBLifetime.expired());
        }
        std::weak_ptr<const void> m_bodyALifetime; ///< 1 番目の剛体の破棄を検知する寿命トークン。
        std::weak_ptr<const void> m_bodyBLifetime; ///< 2 番目の剛体の破棄を検知する寿命トークン。

    protected:
        RigidBody* m_bodyA = nullptr; ///< 拘束を加える 1 番目の剛体の非所有参照。
        RigidBody* m_bodyB = nullptr; ///< 拘束を加える 2 番目の剛体の非所有参照。
    };
} // namespace fbzz::physics
