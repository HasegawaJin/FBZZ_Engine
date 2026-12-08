/// @file    RigidBody.hpp
/// @brief   剛体の状態と力の適用。
/// @author  Hasegawa Jin
/// @date    2026-05-21
#pragma once
#include <Physics/Api.hpp>
#include <Physics/World/RegistrationLifetime.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Math/LinearAlgebra/Quaternion.hpp>

namespace fbzz::physics
{
    class Collider;

    struct AxisLock
    {
        bool x = false; ///< 指定した X 軸成分を固定するかどうか。
        bool y = false; ///< 指定した Y 軸成分を固定するかどうか。
        bool z = false; ///< 指定した Z 軸成分を固定するかどうか。
    };

    /// @brief PhysicsSystem から同期される剛体状態。
    /// @note Scene の Transform は直接所有せず、World::Step 後に外側で反映する。
    class RigidBody
    {
        friend class World;
        friend class Constraint;
        detail::RegistrationLifetime m_registrationLifetime; ///< World の非所有登録が剛体の破棄を検知する寿命トークン。

    public:
        /// @brief 非所有接触キャッシュ用の個体寿命。所有スレッドで観測する。
        [[nodiscard]] std::weak_ptr<const void> ObserveLifetime() const { return m_registrationLifetime.Observe(); }
        /// @brief 力・インパルスの適用。Force は積分時まで蓄積し、Impulse は速度へ即時反映する。
        /// @param[in] force 加える力 [N]。ほぼ 0 でなければ Sleep を解除し、位置の固定軸は 0 にする。
        FBZZ_PHYSICS_API void ApplyForce(const math::Vector3& force);
        /// @brief World 内部用: 重力などの常時力を sleep timer をリセットせず蓄積する。
        /// @note 通常の ApplyForce は Script/API からの外力として扱い WakeUp するが、
        /// @note 重力まで WakeUp すると接地中の剛体が永久に Sleep できない。
        /// @param[in] force 加える力 [N]。位置の固定軸は 0 にする。
        FBZZ_PHYSICS_API void ApplyForceNoWake(const math::Vector3& force);
        /// @brief 作用点を指定して力を加える。重心からの腕との外積で、回転させるトルクも加わる。
        /// @param[in] force 加える力 [N]。
        /// @param[in] worldPoint 力の作用点（ワールド座標 [m]）。
        FBZZ_PHYSICS_API void ApplyForceAtPoint(const math::Vector3& force,
                                const math::Vector3& worldPoint);
        /// @brief 重心へ力積を加え、速度へ即時に反映する。
        /// @param[in] impulse 力積 [N·s]。
        FBZZ_PHYSICS_API void ApplyImpulse(const math::Vector3& impulse);
        /// @brief 重心から外れた点へのインパルス。並進と回転の両方が変わる。
        /// @note 重心へのインパルスは物体を «押す» だけだが、端を殴れば回る。ラグドールが
        /// @note 瓦礫を蹴るときに必要なのは後者で、重心へ入れると不自然な弾き方になる。
        /// @param[in] impulse 力積 [N·s]。
        /// @param[in] worldPoint 力積の作用点（ワールド座標 [m]）。
        FBZZ_PHYSICS_API void ApplyImpulseAtPoint(const math::Vector3& impulse,
                                 const math::Vector3& worldPoint);
        /// @brief PhysicsSolver から使用。
        /// @param[in] angularImpulse 角力積。逆慣性を掛けて角速度へ即時に加える。
        FBZZ_PHYSICS_API void ApplyAngularImpulse(const math::Vector3& angularImpulse);
        /// @brief トルクを蓄積する。積分時に角速度へ反映する。
        /// @param[in] torque 加えるトルク [N·m]。ほぼ 0 でなければ Sleep を解除する。
        FBZZ_PHYSICS_API void ApplyTorque(const math::Vector3& torque);
        /// @brief World 内部用: Volume が毎 substep 掛ける環境トルク。ApplyForceNoWake と同じ理由で Wake しない。
        /// @param[in] torque 加えるトルク [N·m]。
        FBZZ_PHYSICS_API void ApplyTorqueNoWake(const math::Vector3& torque);

        /// @brief 積分 (半陰的オイラー法、World::Step から呼ばれる)。
        /// @param[in] dt 積分する時間 [秒]。Sleep 中は力とトルクを捨てるだけ。
        FBZZ_PHYSICS_API void Integrate(float dt);

        /// @brief 質量の設定。負値可 (反重力挙動用として許容する)。
        /// @param[in] mass 質量 [kg]。0 または Static では逆質量が 0 になる。
        FBZZ_PHYSICS_API void SetMass(float mass);
        float GetMass()    const { return m_mass; }
        float GetInvMass() const { return (m_isStatic || m_isSleeping) ? 0.0f : m_invMass; }
        bool  IsStatic()   const { return m_isStatic; }
        bool  IsSleeping() const { return m_isSleeping; }
        /// @return 蓄積した力・トルクと逆慣性を含む全数値状態が有限なら true。所有 pointer は参照しない。
        [[nodiscard]] FBZZ_PHYSICS_API bool IsFiniteState() const;
        /// @brief Sleep を解除してタイマーを 0 に戻す。Static では何もしない。
        FBZZ_PHYSICS_API void  WakeUp();
        /// @brief 速度・力・トルクを 0 にして Sleep 状態へ入る。Static や allowSleeping が false なら何もしない。
        FBZZ_PHYSICS_API void  Sleep();
        /// @brief 速度が閾値以下の時間を数え、sleepTime を超えたら Sleep させる。閾値を超えれば WakeUp する。
        /// @param[in] dt 経過時間 [秒]。
        /// @param[in] linearThreshold 線速度の閾値 [m/s]。
        /// @param[in] angularThreshold 角速度の閾値 [rad/s]。
        /// @param[in] sleepTime 閾値以下が続くと Sleep する時間 [秒]。
        FBZZ_PHYSICS_API void  UpdateSleepState(float dt, float linearThreshold, float angularThreshold, float sleepTime);

        /// @name 状態アクセス
        /// @{
        math::Vector3    GetPosition()        const { return m_position;        }
        math::Vector3    GetVelocity()        const { return m_velocity;        }
        math::Quaternion GetRotation()        const { return m_rotation;        }
        math::Vector3    GetAngularVelocity() const { return m_angularVelocity; }

        /// @brief 位置を設定する。固定した軸は現在値のまま。
        /// @param[in] pos ワールド座標 [m]。
        FBZZ_PHYSICS_API void SetPosition(const math::Vector3& pos);
        /// @brief 線速度を設定する。固定した軸は 0 にし、ほぼ 0 でなければ Sleep を解除する。
        /// @param[in] vel 線速度 [m/s]。
        FBZZ_PHYSICS_API void SetVelocity(const math::Vector3& vel);
        /// @brief 角速度を設定する。固定した軸は 0 にし、ほぼ 0 でなければ Sleep を解除する。
        /// @param[in] angVel 角速度 [rad/s]。
        FBZZ_PHYSICS_API void SetAngularVelocity(const math::Vector3& angVel);
        /// @brief 姿勢を設定する。正規化して保持する。
        /// @param[in] rot ワールド姿勢。
        FBZZ_PHYSICS_API void SetRotation(const math::Quaternion& rot);
        /// @brief 移動を止める軸を設定し、蓄積済みの速度と力にも反映する。
        /// @param[in] lock true の軸の移動を止める。
        FBZZ_PHYSICS_API void SetFreezePosition(const AxisLock& lock);
        /// @brief 回転を止める軸を設定し、蓄積済みの角速度とトルクにも反映する。
        /// @param[in] lock true の軸まわりの回転を止める。
        FBZZ_PHYSICS_API void SetFreezeRotation(const AxisLock& lock);
        AxisLock GetFreezePosition() const { return m_freezePosition; }
        AxisLock GetFreezeRotation() const { return m_freezeRotation; }
        /// @}

        /// @name 動作制御
        /// @{
        bool  m_isStatic    = false;  ///< @brief true のとき積分・衝突解決をスキップ
        /// @}

        /// @brief コライダーの形状から慣性を求めるよう設定する。手動で指定した慣性は解除する。
        /// @param[in] collider 慣性の計算元。非所有で、nullptr なら等方の単位慣性になる。
        FBZZ_PHYSICS_API void SetInertiaFromCollider(const Collider* collider);
        /// @brief ボディ空間の対角慣性を手動で指定する。
        /// @note ボディ空間の対角慣性 [kg·m²]。全軸有限かつ正でなければ変更せず false。形状の再指定で解除。
        /// @param[in] inertia 各軸まわりの慣性 [kg·m²]。
        /// @return 全軸が有限かつ正なら true。
        [[nodiscard]] FBZZ_PHYSICS_API bool SetInertiaDiagonal(const math::Vector3& inertia);
        /// @brief 非所有の慣性計算元。次の再計算前に呼び出し側が寿命を照合し、失効した pointer を参照しない。
        [[nodiscard]] const Collider* GetInertiaCollider() const { return m_inertiaCollider; }

        /// @brief 媒質 (風・水流) との結合係数 [1/s]。FlowVolume が F = k * m * (v_flow - v) で使う。
        /// @note 既定 0 = 流れを受けない (オプトイン)。既定で全剛体が風に流されると、
        /// @note 置いてある箱や敵が勝手に動き出す。粒子と違って剛体はゲームプレイの
        /// @note 当事者なので、受けるかどうかは体ごとに宣言させる。
        /// @note 正本は RigidBodyComponent::flowCoupling で、PhysicsSystem が毎フレーム
        /// @note ここへ押し込む。ランタイム専用なので RigidBodySerializer は書かない。
        /// @see Docs/design/flow-field.md §2
        void SetFlowCoupling(float coupling) { m_flowCoupling = coupling; }
        [[nodiscard]] float GetFlowCoupling() const { return m_flowCoupling; }

        /// @name 拡張プロパティ
        /// @{

        float m_charge = 0.0f; ///< Magnetic VolumeComponent 用の Lorentz 力 F = m_charge * (v × B)。0 のとき磁場の影響を受けない。

        /// @brief N 体重力引力用 (World::ApplyGravitationalAttraction)。true のとき同フラグを持つ
        /// @note 他ボディと F = G*m₁*m₂/r² を双方向で受ける。
        bool  m_isGravitationalSource = false; ///< 万有引力の相互作用に参加するかどうか。
        float m_gravitationalMass     = 1.0f;  ///< @brief 慣性質量 m_mass と独立して設定可

        void* m_userData = nullptr;  ///< @brief engine 側コンポーネントへのポインタ (衝突コールバック用)。Physics は型を知らない。

        /// @brief CCD (Continuous Collision Detection) 設定。SphereCollider を持つ高速・小型オブジェクトのみ有効にする。
        bool  m_useCCD    = false;  ///< @brief true のとき World::CCDPhase で TOI を計算する
        float m_ccdRadius = 0.5f;   ///< @brief CCD 判定の代表半径 (SphereCollider の半径に合わせる)

        bool  m_useGravity  = true; ///< 重力と減衰のゲーム向け調整値。World の重力ベクトルは共有し、剛体ごとに倍率だけ変える。
        float m_gravityScale = 1.0f; ///< World の重力に掛ける剛体ごとの倍率。
        float m_timeScale = 1.0f; ///< ワールドのステップに対する時計倍率。ランタイム専用。
        float m_linearDrag   = 0.0f; ///< 移動速度の減衰率。1 秒当たりの強さをステップ幅に応じて適用する。
        float m_angularDrag  = 0.0f; ///< 回転速度に掛ける減衰率。直進の減衰とは独立に設定する。
        bool  m_allowSleeping = true; ///< 低速の状態が続いたとき、この剛体のシミュレーションを休止してよいか。
        bool  m_isSleeping = false; ///< 現在休止中か。加力などで起床すると移動と回転の更新を再開する。
        float m_sleepTimer = 0.0f; ///< 並進と回転の両方が休止しきい値以下だった連続時間（秒）。
        /// @}

    private:
        /// @name 状態
        /// @{
        math::Vector3    m_position;            ///< @brief ワールド空間の位置
        math::Vector3    m_velocity;            ///< @brief ワールド空間の速度
        math::Vector3    m_force;               ///< @brief ワールド空間の合計力 (次のステップで速度に反映)
        math::Quaternion m_rotation;            ///< @brief ワールド空間の回転 (単位クォータニオン)
        math::Vector3    m_angularVelocity;     ///< @brief ワールド空間の角速度 (回転軸 * 角速度の大きさ)
        math::Vector3    m_torque;              ///< @brief ワールド空間の合計トルク (次のステップで角速度に反映)
        /// @}

        float m_mass = 1.0f; ///< @brief 質量 (負値可)
        float m_invMass = 1.0f; ///< @brief m_isStatic == true のとき 0。m_mass < 0 のとき負になる (反重力挙動)

        /// @brief 対角慣性テンソルの逆数 (ボディ空間)。完全な 3x3 テンソルではなく対角近似にして、
        /// @note Step 4-6 の単純なソルバーに合わせる。SetMass() / SetInertiaFromCollider() 呼び出し時に
        /// @note 自動再計算される。m_isStatic == true のとき {0,0,0}。
        math::Vector3 m_invInertiaDiag = { 1.0f, 1.0f, 1.0f }; ///< 主軸座標系での対角逆慣性 [1/(kg·m²)]。
        const Collider* m_inertiaCollider = nullptr; ///< 慣性を再計算するときに借りる形状。剛体は形状の寿命を所有しない。
        math::Vector3 m_authoredInertia = math::Vector3::ZERO; ///< 形状からの計算を上書きする、物体の各軸まわりの慣性。形状を再指定すると解除する。
        AxisLock m_freezePosition; ///< ワールドの指定軸に沿う移動を止めるための軸別設定。
        AxisLock m_freezeRotation; ///< ワールドの指定軸まわりの角速度やトルクを抑えるための軸別設定。
        float m_flowCoupling = 0.0f; ///< @brief 媒質との結合係数 [1/s]。0 で流れを受けない

        /// @brief 質量・形状・手動指定の慣性から、逆慣性の対角成分を求め直す。
        FBZZ_PHYSICS_API void RecomputeInertia();
        /// @brief 位置を固定した軸の成分を base に置き換える。
        /// @param[in] value 固定を適用する値。
        /// @param[in] base 固定軸で使う値。
        FBZZ_PHYSICS_API math::Vector3 ApplyPositionFreeze(const math::Vector3& value,
                                          const math::Vector3& base) const;
        /// @brief 回転を固定した軸の成分を 0 にする。
        /// @param[in] value 固定を適用する値。
        FBZZ_PHYSICS_API math::Vector3 ApplyRotationFreeze(const math::Vector3& value) const;

    public:
        /// @brief ワールド空間で I⁻¹ * v を計算する (= R * (m_invInertiaDiag ⊙ (Rᵀ * v)))。
        /// @note PhysicsSolver::Resolve から使用するため public。
        /// @param[in] v ワールド空間のベクトル（トルクや角力積）。
        /// @return 逆慣性を掛けた結果。Static と Sleep 中は 0。
        FBZZ_PHYSICS_API math::Vector3 ApplyInvInertia(const math::Vector3& v) const;
    };
} // namespace fbzz::physics
