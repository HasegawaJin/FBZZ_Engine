/// @file    XPBDContact.hpp
/// @brief   NarrowPhase が作った接触点 1 個を substep の中で解く拘束
/// @author  Hasegawa Jin
/// @date    2026-09-03

/// @note NarrowPhase が返す接触点を使い、検出方法は既存 PhysicsSolver と共有する。
/// @note 同じ XPBD solver の剛体同士は双方を動かす。World 側は姿勢を再積分せず、双方の有効質量で求めた反作用を substep 境界で返す。
/// @see Docs/design/active-ragdoll.md
#pragma once
#include <Physics/Api.hpp>

#include <Physics/Solver/XPBD/XPBDConstraint.hpp>

namespace fbzz::physics
{
    /// @brief NarrowPhase が作った接触点 1 個を substep の中で解く拘束。
    class XPBDContact final : public XPBDConstraint
    {
    public:
        /// @brief 接触点 1 個ぶんの条件を設定し、前回の累積状態を初期化する。
        /// @param[in] body        法線 (+normal) の向きへ押し出される剛体。null にはしない。
        /// @param[in] other       相手。null で «動かない世界» (静的コライダー)。
        /// @param[in] solveOther  true で相手も動かす。false なら反作用を力積として溜める。
        /// @param[in] worldPoint  接触点 (ワールド)。
        /// @param[in] normal      other → body の向き。正規化して渡すこと。
        /// @param[in] depth       符号付き貫通深さ [m]。負は近接した予測接触。
        /// @param[in] friction    クーロン摩擦係数。
        /// @param[in] restitution 反発係数 [0,1]。
        FBZZ_PHYSICS_API void Set(RigidBody*           body,
                 RigidBody*           other,
                 bool                 solveOther,
                 const math::Vector3& worldPoint,
                 const math::Vector3& normal,
                 float                depth,
                 float                friction,
                 float                restitution);

        /// @brief 同じ連続接触の固着点だけを引き継ぐ。法線 λ や衝撃速度は持ち越さない。
        /// @param[in] previous 前回の substep で同じ接触だった拘束。
        FBZZ_PHYSICS_API void ContinueFrictionFrom(const XPBDContact& previous);
        /// @brief 静摩擦係数を設定する。
        /// @param[in] friction 静摩擦係数。
        void SetStaticFriction(float friction) { m_staticFriction=friction; }
        /// @brief 近接した予測接触を法線拘束として維持する許容幅を設定する。
        /// @param[in] slop 許容幅 [m]。負の値は 0 にする。
        /// @pre slop は有限かつ非負の m。近接点の法線拘束を維持する数値許容。
        void SetContactSlop(float slop) { m_contactSlop=slop>0.0f ? slop : 0.0f; }
        /// @return 離隔が接触許容幅以下なら true。
        [[nodiscard]] bool IsTouching() const { return m_separation<=m_contactSlop; }
        /// @brief 蓄積した法線と摩擦の λ を捨てる。
        FBZZ_PHYSICS_API void ResetLambda() override;
        /// @brief 貫通があれば法線方向へ押し出し、続けて摩擦を解く。
        /// @param[in] h substep の刻み [s]。
        FBZZ_PHYSICS_API void SolvePosition(float h) override;
        /// @brief 接触は硬い補正として扱うので、物理パスでは何もしない。
        void SolvePhysicalPosition(float) override {}
        /// @brief 補正パスでも SolvePosition と同じ処理を行う。
        /// @param[in] h substep の刻み [s]。
        void SolveCorrectionPosition(float h) override { SolvePosition(h); }
        /// @brief 反発と動摩擦を速度として反映する。
        /// @param[in] h substep の刻み [s]。
        FBZZ_PHYSICS_API void SolveVelocity(float h) override;


        /// @brief 解かなかった相手へ返すべき力積 [N·s]。**符号は «相手が受ける» 向き**。
        /// @note 次の substep が相手の更新済み速度を読む前に ApplyImpulseAtPoint へ一度だけ渡す。
        [[nodiscard]] math::Vector3 ReactionImpulse() const { return m_reaction; }
        /// @brief 未反映の反作用を消費する。返値を相手へ反映してから次の速度パスを呼ぶ。
        [[nodiscard]] math::Vector3 TakeReactionImpulse() {
            const auto impulse=m_reaction;
            m_reaction=math::Vector3::ZERO;
            return impulse;
        }
        /// @return 接触点のワールド座標。
        [[nodiscard]] math::Vector3 ContactPointWorld() const { return m_worldPoint; }
        /// @brief other → body の向き。デバッグ表示が «どちらへ押し返しているか» を出すのに使う。
        /// @param[in] position 候補の剛体ワールド位置。
        /// @param[in] rotation 候補の剛体ワールド姿勢。
        [[nodiscard]] math::Vector3 GetNormal() const { return m_normal; }
        [[nodiscard]] RigidBody*    GetBody() const { return m_body; }
        [[nodiscard]] RigidBody*    GetOther() const { return m_other; }
        [[nodiscard]] bool          IsOtherSolved() const { return m_solveOther; }
        /// @brief 直前の substep の貫通深さ [m]。0 は貫通なし。接触許容内かは IsTouching で判定する。
        [[nodiscard]] float GetPenetration() const { return m_penetration; }
        /// @brief 候補のワールド姿勢が相手との貫通や継続した静的接触の滑りを増やすかを調べる。
        /// @param[in] additionalSlip 姿勢復帰のため許容する追加の接線変位 [m]。
        /// @param[in] smoothSlipTolerance 接触許容幅を固着点の残差へ連続的に加える。
        /// @return 候補を採用しても貫通や滑りが許容を超えなければ true。
        [[nodiscard]] FBZZ_PHYSICS_API bool AllowsPoseCorrection(const math::Vector3& position,
            const math::Quaternion& rotation, float additionalSlip, bool smoothSlipTolerance) const;

    private:
        /// @return body 側のアンカーのワールド座標。
        [[nodiscard]] FBZZ_PHYSICS_API math::Vector3 AnchorA() const;
        /// @return other 側のアンカーのワールド座標。other を解かない場合は保存した相手側アンカー。
        [[nodiscard]] FBZZ_PHYSICS_API math::Vector3 AnchorB() const;
        /// @brief 反発の基準にする法線方向の接近速度を、位置補正の前に一度だけ記録する。
        FBZZ_PHYSICS_API void CaptureApproachSpeed();
        /// @brief 静摩擦で接線方向のずれを打ち消す。
        /// @param[in] h substep の刻み [s]。
        /// @param[in] rA body の重心からアンカーへのワールドベクトル。未使用。
        /// @param[in] rB other の重心からアンカーへのワールドベクトル。未使用。
        FBZZ_PHYSICS_API void SolveFriction(float h, const math::Vector3& rA, const math::Vector3& rB);

        RigidBody*    m_body  = nullptr; ///< 法線の向きに押し出す剛体の非所有参照。
        RigidBody*    m_other = nullptr; ///< 反作用を受ける相手の剛体の非所有参照。nullptr は動かない世界。
        bool          m_solveOther = false; ///< 相手の剛体の姿勢もこの拘束で補正するかどうか。

        math::Vector3 m_anchorA; ///< 接触点。body 側は必ずローカル、other 側は «解くならローカル、解かないならワールド»。
        math::Vector3 m_anchorB; ///< 相手側のアンカー [m]。相手を解くなら剛体ローカル、それ以外はワールド座標。
        math::Vector3 m_worldPoint; ///< 接触の通知や反作用に使うワールド接触点 [m]。
        math::Vector3 m_normal{ 0.0f, 1.0f, 0.0f }; ///< 相手から押し出す剛体へ向くワールド単位法線。
        float         m_depth       = 0.0f; ///< 接触開始時の符号付き貫通深さ [m]。負値は近接点。
        float         m_separation = 0.0f; ///< 位置補正後の法線方向の離隔 [m]。負値は貫通。
        float         m_contactSlop = 0.0f; ///< 近接を接触として維持する許容距離 [m]。
        float         m_friction    = 0.0f; ///< 接触の動摩擦係数。
        float         m_staticFriction = 0.0f; ///< 固着中の接触に使う静摩擦係数。
        math::Vector3 m_stickA; ///< 接触が固着したときの剛体ローカルの基準点 [m]。
        math::Vector3 m_stickB; ///< 接触が固着したときの相手側の基準点 [m]。
        bool m_continuous = false; ///< 前の接触から固着点を引き継いだかどうか。
        bool m_staticHeld = false; ///< 静摩擦により現在の基準点を保持できているかどうか。
        float         m_restitution = 0.0f; ///< 衝突時の法線方向の反発係数。

        float         m_lambdaNormal   = 0.0f; ///< 位置パスで蓄積した法線拘束の乗数。
        float         m_lambdaFriction = 0.0f; ///< 位置パスで蓄積した摩擦拘束の乗数。
        float         m_penetration    = 0.0f; ///< 直近のサブステップで得た非負の貫通深さ [m]。
        float         m_approachSpeed  = 0.0f; ///< この substep のはじめ (位置パスより前) の法線相対速度。反発の基準。
        bool m_hasApproachSpeed = false; ///< この接触で衝突前の接近速度を保存したかどうか。
        float m_velocityNormal = 0.0f; ///< substep 内の速度力積 [N·s]。反復の差分でなく累積値を法線・摩擦円錐へ射影する。
        math::Vector3 m_velocityFriction = math::Vector3::ZERO; ///< 速度パスで蓄積した接線方向の力積 [N·s]。
        math::Vector3 m_reaction; ///< 相手の剛体に返す、未反映のワールド力積 [N·s]。


    };
} // namespace fbzz::physics
