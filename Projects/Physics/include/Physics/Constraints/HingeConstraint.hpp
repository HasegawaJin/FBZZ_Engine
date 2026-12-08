/// @file    HingeConstraint.hpp
/// @brief   ピボット点を共有する簡易ヒンジ制約。
/// @author  Hasegawa Jin
/// @date    2026-05-22
#pragma once
#include <Physics/Api.hpp>
#include <Physics/Constraints/Constraint.hpp>

namespace fbzz::physics
{
    /// @brief 2 つのローカルアンカーを同じワールド位置へ寄せる。
    /// @note 軸はデバッグ表示と将来の角度制限用に保持する。
    class HingeConstraint : public Constraint
    {
    public:
        /// @brief 共通の軸まわりにだけ回転できるヒンジを構築する。
        /// @param[in] bodyA 一端の剛体。
        /// @param[in] bodyB もう一端の剛体。
        /// @param[in] localAnchorA bodyA のローカル空間での接続点。
        /// @param[in] localAnchorB bodyB のローカル空間での接続点。
        /// @param[in] axis 回転軸のワールド方向。内部で正規化する。
        FBZZ_PHYSICS_API HingeConstraint(RigidBody* bodyA,
                        RigidBody* bodyB,
                        const math::Vector3& localAnchorA,
                        const math::Vector3& localAnchorB,
                        const math::Vector3& axis);

        /// @brief 接続点を一致させ、角度制限が有効なら範囲へ収める。
        /// @param[in] dt 未使用。
        FBZZ_PHYSICS_API void SolvePosition(float dt) override;
        /// @brief モーターが有効なら目標角速度へ近づけるトルクを加える。
        /// @param[in] dt 時間刻み [s]。
        FBZZ_PHYSICS_API void ApplyForce(float dt) override;
        ConstraintType GetType() const override { return ConstraintType::HINGE; }

        /// @brief 回転角の許容範囲を有効にする。
        /// @param[in] minAngleRad 下限角 [rad]。
        /// @param[in] maxAngleRad 上限角 [rad]。大小が逆なら入れ替えて扱う。
        FBZZ_PHYSICS_API void SetLimits(float minAngleRad, float maxAngleRad);
        /// @brief 回転角の制限を無効にする。
        FBZZ_PHYSICS_API void ClearLimits();
        /// @brief 軸まわりの目標角速度を与えるモーターを有効にする。
        /// @param[in] targetAngularSpeed 目標とする相対角速度 [rad/s]。
        /// @param[in] maxTorque 出せるトルクの上限。負の値は 0 として扱う。
        FBZZ_PHYSICS_API void SetMotor(float targetAngularSpeed, float maxTorque);
        /// @brief モーターを無効にする。
        FBZZ_PHYSICS_API void ClearMotor();

        math::Vector3 m_localAnchorA; ///< 回転軸が通る A の剛体ローカルの点 [m]。
        math::Vector3 m_localAnchorB; ///< 回転軸が通る B の剛体ローカルの点 [m]。
        math::Vector3 m_axis; ///< ヒンジが回転を許す軸。
        bool  m_limitEnabled = false; ///< ヒンジの角度を上下限内に制限するかどうか。
        float m_minAngle = 0.0f; ///< ヒンジの基準姿勢からの回転下限 [rad]。
        float m_maxAngle = 0.0f; ///< ヒンジの基準姿勢からの回転上限 [rad]。
        bool  m_motorEnabled = false; ///< ヒンジ軸まわりの速度を駆動するかどうか。
        float m_motorTargetSpeed = 0.0f; ///< ヒンジ軸まわりの目標角速度 [rad/s]。
        float m_motorMaxTorque = 0.0f; ///< モーターが加えるトルクの絶対値の上限 [N·m]。

    private:
        math::Vector3 m_referenceA; ///< A の剛体ローカルで回転角の原点を定める参照方向。
        math::Vector3 m_referenceB; ///< B の剛体ローカルで回転角の原点を定める参照方向。
        /// @brief 参照方向から測った A に対する B の回転角を求める。
        /// @return 回転角 [rad]。範囲は [-π, π]。どちらかの剛体が nullptr なら 0。
        FBZZ_PHYSICS_API float CurrentAngle() const;
    };
} // namespace fbzz::physics
