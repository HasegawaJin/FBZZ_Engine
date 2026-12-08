/// @file    XPBDSolver.hpp
/// @brief   小さい substep を大量に回す位置ベースの剛体ソルバ
/// @author  Hasegawa Jin
/// @date    2026-09-02

/// @note 大きい質量比の関節連鎖は PGS の反復増加でなく、小さい substep で収束させる。
/// @note ばね・モーターの更新から速度を再構成し、硬い位置補正を速度へ混ぜない。
/// @see Docs/design/active-ragdoll.md
#pragma once
#include <Physics/Api.hpp>

#include <Physics/Solver/XPBD/XPBDConstraint.hpp>

#include <memory>
#include <vector>

namespace fbzz::physics
{
    /// @brief 位置射影の扱い。MOTION は射影した動きを速度へ反映し、LIMIT は射影の外向き速度だけを除く。
    enum class XPBDProjectionMode { MOTION, LIMIT };
    /// @brief 預かった剛体を substep で積分し、拘束を解く。
    /// @note ボディの寿命はこのクラスの外にある。**剛体を破棄する前に RemoveBody /
    /// @note ClearBodies を呼ぶこと** — デストラクタでは触らない (既に壊れている可能性がある)。
    /// @note **同じ剛体を World にも積分させないこと。** World::Step とこのループの両方が
    /// @note 積分すると 1 フレームで 2 回進み、重力が 2 倍かかった上に速度の定義が食い違う。
    /// @note World へは «衝突形状としてだけ» 登録する (静的扱い) か、World から外す。
    class XPBDSolver
    {
    public:
        /// @brief 1 フレームを substeps 回に割って解く。
        /// @param[in] dt フレームの時間刻み [s]。
        FBZZ_PHYSICS_API void Step(float dt);
        /// @brief 位置射影の callback 付きで 1 フレームを解く。MOTION 扱い。
        /// @param[in] dt フレームの時間刻み [s]。
        /// @param[in] projectPositions 剛体の位置を直接動かす callback。nullptr なら射影しない。
        /// @param[in] context callback へ渡す任意のポインタ。
        /// @note 接触の位置解決後、速度を再計算する前に射影する。context はこの呼び出し中のみ参照する。
        FBZZ_PHYSICS_API void Step(float dt, void (*projectPositions)(void*), void* context);
        /// @brief 接触の再構築と位置射影の callback 付きで 1 フレームを解く。MOTION 扱い。
        /// @param[in] dt フレームの時間刻み [s]。
        /// @param[in] prepareContacts 各 substep の積分後に呼ぶ callback。nullptr なら呼ばない。
        /// @param[in] projectPositions 剛体の位置を直接動かす callback。nullptr なら射影しない。
        /// @param[in] context callback へ渡す任意のポインタ。
        /// @note prepareContacts は各 substep の積分後、拘束解決前に呼ぶ。接触配列の再構築はこの中で行える。
        FBZZ_PHYSICS_API void Step(float dt, void (*prepareContacts)(void*),
                                  void (*projectPositions)(void*), void* context);
        /// @brief 射影の扱いと補正反復回数を指定して 1 フレームを解く。
        /// @param[in] dt フレームの時間刻み [s]。
        /// @param[in] prepareContacts 各 substep の積分後に呼ぶ callback。nullptr なら呼ばない。
        /// @param[in] projectPositions 剛体の位置を直接動かす callback。nullptr なら射影しない。
        /// @param[in] context callback へ渡す任意のポインタ。
        /// @param[in] mode 射影した動きの扱い。
        /// @param[in] correctionIterations 各 substep で硬い関節と接触を解き直す回数。最小 1。
        /// @note LIMIT は姿勢を接触補正の前に制限し、外向きの速度だけを除く。
        FBZZ_PHYSICS_API void Step(float dt, void (*prepareContacts)(void*),
                                  void (*projectPositions)(void*), void* context, XPBDProjectionMode mode,
                                  int correctionIterations = 4);

        /// @brief 1 フレームを割るサブステップ数を設定する。
        /// @param[in] substeps サブステップ数。1 から 64 の範囲へ丸める。
        /// @note 既定 8。増やすほど硬い拘束が安定するが、線形にコストが増える。
        FBZZ_PHYSICS_API void SetSubsteps(int substeps);
        /// @return 現在のサブステップ数。
        [[nodiscard]] int GetSubsteps() const { return m_substeps; }

        /// @brief 積分時に加える重力加速度を設定する。
        /// @param[in] gravity 重力加速度 [m/s²]。
        void SetGravity(const math::Vector3& gravity) { m_gravity = gravity; }
        /// @return 現在の重力加速度 [m/s²]。
        [[nodiscard]] math::Vector3 GetGravity() const { return m_gravity; }

        /// @brief 積分対象へ加える。同じ剛体を二重に登録しても 1 つとして扱う。
        /// @note Sleep を止める理由: RigidBody は sleep 中に invMass も I⁻¹ も 0 を返す。
        /// @note そのまま拘束へ入れると «動かない剛体» になり、症状は «ラグドールが固まる»
        /// @note で原因が sleep だとは画面から分からない。外部から駆動するボディなので
        /// @note 預かっている間は寝かせず、外すときに元の設定へ戻す。
        /// @param[in] body 預ける剛体。非所有。
        FBZZ_PHYSICS_API void AddBody(RigidBody* body);
        /// @brief 積分対象から外し、休止の許可を AddBody 時点の値へ戻す。
        /// @param[in] body 外す剛体。登録が無ければ何もしない。
        FBZZ_PHYSICS_API void RemoveBody(RigidBody* body);
        /// @brief すべての剛体を外し、休止の許可を AddBody 時点の値へ戻す。
        FBZZ_PHYSICS_API void ClearBodies();
        /// @return 預かっている剛体の数。
        [[nodiscard]] int GetBodyCount() const { return static_cast<int>(m_bodies.size()); }

        /// @brief 永続的な拘束を追加する。
        /// @param[in] constraint 追加する拘束。所有権を受け取る。nullptr は無視する。
        FBZZ_PHYSICS_API void AddConstraint(std::unique_ptr<XPBDConstraint> constraint);
        /// @brief 所有している永続的な拘束をすべて破棄する。一時拘束には触れない。
        FBZZ_PHYSICS_API void ClearConstraints();
        /// @return 永続的な拘束の数。
        [[nodiscard]] int GetConstraintCount() const
        {
            return static_cast<int>(m_constraints.size());
        }

        /// @brief 毎フレーム作り直す拘束 (接触)。**所有しない** ─ 実体は呼び出し側が
        /// @note 使い回す配列で持ち、フレームごとに Clear → Add し直す。
        /// @note 所有する側と分ける理由: 接触は «誰と触れているか» が毎フレーム変わるので、
        /// @note unique_ptr で持つと毎フレーム確保と解放が走る。関節のように寿命が長いものと
        /// @note 同じ器に入れると、ClearConstraints が関節まで落としてしまう。

        /// @brief 常に永続拘束の**後**に解かれる。硬いもの (関節) より接触を後に置くと
        /// @note «骨がわずかに伸びてでも床から出る» になり、逆だと足が床へ沈む。
        FBZZ_PHYSICS_API void ClearTransient();
        /// @brief 一時拘束 (接触) を追加する。
        /// @param[in] constraint 追加する拘束。非所有で、呼び出し側が寿命を保証する。nullptr は無視する。
        FBZZ_PHYSICS_API void AddTransient(XPBDConstraint* constraint);
        /// @return 一時拘束の数。
        [[nodiscard]] int GetTransientCount() const
        {
            return static_cast<int>(m_transient.size());
        }

    private:
        struct BodyState
        {
            RigidBody*       body = nullptr; ///< ソルバーが姿勢と速度を更新する剛体の非所有参照。
            math::Vector3    prevPosition; ///< サブステップを進める前のワールド位置 [m]。
            math::Quaternion prevRotation; ///< サブステップを進める前のワールド姿勢。
            math::Vector3 physicalPosition; ///< 物理パスで更新したワールド位置 [m]。
            math::Quaternion physicalRotation; ///< 物理パスで更新したワールド姿勢。
            math::Vector3 projectionTranslation; ///< 位置射影で加えたワールド変位 [m]。
            math::Quaternion projectionRotation; ///< 位置射影で加えた姿勢の差分。
            bool             restoreSleeping = true; ///< AddBody 時点の m_allowSleeping。外すときに戻す。
        };

        /// @brief 重力と線形・角ドラッグで速度を更新し、位置と姿勢を 1 サブステップ先へ進める。
        /// @param[in,out] state 対象の剛体の作業状態。進める前の位置と姿勢を記録する。
        /// @param[in] h サブステップの時間刻み [s]。
        FBZZ_PHYSICS_API void Integrate(BodyState& state, float h) const;
        /// @brief 物理パスの位置と姿勢の変化から速度と角速度を求め直す。
        /// @param[in] state 対象の剛体の作業状態。
        /// @param[in] h サブステップの時間刻み [s]。
        FBZZ_PHYSICS_API void DeriveVelocity(const BodyState& state, float h) const;
        /// @brief 位置射影の向きを許容領域の内側とみなし、外向きの速度と角速度だけを取り除く。
        /// @param[in] state 射影量を記録した剛体の作業状態。
        static void LimitProjectionVelocity(const BodyState& state);

        std::vector<BodyState>                       m_bodies; ///< このソルバーが積分と位置補正を行う剛体の作業配列。
        std::vector<std::unique_ptr<XPBDConstraint>> m_constraints; ///< このソルバーが各刻みで解く XPBD 拘束。
        std::vector<XPBDConstraint*>                 m_transient; ///< 非所有。呼び出し側が寿命を保証する (接触)。
        math::Vector3                                m_gravity{ 0.0f, -9.81f, 0.0f }; ///< 積分時に加えるワールド空間の重力加速度 [m/s²]。
        int                                          m_substeps = 8; ///< 1 回の Update を分けるサブステップ数。
    };
} // namespace fbzz::physics
