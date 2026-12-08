/// @file    XPBDConstraint.hpp
/// @brief   XPBD の拘束インターフェースと、位置・角度補正の共通形
/// @author  Hasegawa Jin
/// @date    2026-09-02

/// @note 既存の Constraint と別系統にする理由: Constraint は «積分の後に 1 回だけ位置を直す»
/// @note 前提で速度を直さない。関節体を立たせたまま支えるには小さい substep を大量に回して
/// @note 毎回解き直し、位置から速度を出し直す必要があり、同じ基底に乗せると両方が
/// @note 中途半端になる。既存の Constraint はロープ・バネ用にそのまま残す。
/// @note 剛性ではなく compliance (剛性の逆数) で持つ理由: 位置射影を «1 ステップで詰める割合»
/// @note で書くと定常たわみが刻みの 2 乗に比例して変わる。compliance α なら定常たわみが
/// @note α·トルクになり刻みに依らない ─ 単位が [rad/(N·m)] の物理量になるため。
#pragma once
#include <Physics/Api.hpp>

#include <Math/LinearAlgebra/Quaternion.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>
#include <Physics/Dynamics/RigidBody.hpp>

namespace fbzz::physics
{
    /// @note XPBDSolver が substep ごとに解く拘束。
    class XPBDConstraint
    {
    public:
        virtual ~XPBDConstraint() = default;

        /// @brief substep のはじめに呼ばれる。蓄積した λ を捨てる。
        /// @note λ を跨いで持ち越すと «誤差を溜めて押し返す» 積分項になり、大きな誤差が続く
        /// @note 場面 (被弾のひるみ) でワインドアップして離した瞬間に跳ね返る。定常誤差は
        /// @note compliance が決めるので溜める必要が無い。
        /// @note 純粋仮想にする理由: XPBDSolver は substep ごとに無条件で呼ぶ。空の既定実装を
        /// @note 置くと λ を持つ拘束を新規に足したとき実装し忘れても動いてしまい、
        /// @note 上のワインドアップだけが症状として出る。λ を持たない拘束は空実装を明示する。
        virtual void ResetLambda() = 0;

        /// @brief 位置パス。
        /// @param[in] h substep の刻み [s]。
        virtual void SolvePosition(float h) = 0;

        /// @brief 速度へ反映するばね・モーターの位置更新。硬い幾何補正と分離する。
        /// @param[in] h substep の刻み [s]。
        virtual void SolvePhysicalPosition(float h) { SolvePosition(h); }
        /// @brief 接続・可動域・接触の硬い位置補正。運動エネルギーを生成しない。
        /// @param[in] h substep の刻み [s]。
        /// @see https://box2d.org/posts/2024/02/solver2d/ Nonlinear Gauss-Seidel の擬似速度と実速度の分離。
        virtual void SolveCorrectionPosition(float h) { (void)h; }

        /// @brief 速度パス。物理的な姿勢差から実速度を出し直した後に呼ぶ。幾何補正は含めない。
        /// @param[in] h substep の刻み [s]。
        virtual void SolveVelocity(float h) { (void)h; }
    };

    /// @brief 回転ベクトル angular を h 倍して q へ積み、正規化する。
    /// @param[in] q 現在の姿勢。
    /// @param[in] angular 回転ベクトル (軸 × 角度) [rad]。
    /// @param[in] h angular に掛ける倍率。
    /// @return 回転を積んで正規化した姿勢。
    /// @note h = 1 なら «回転補正をそのまま当てる» 意味になる。
    [[nodiscard]] FBZZ_PHYSICS_API math::Quaternion IntegrateRotation(const math::Quaternion& q,
                                                     const math::Vector3&    angular,
                                                     float                   h);

    /// @brief 2 つの姿勢の差から角速度を出す。substep 末の速度更新で使う。
    /// @param[in] previous 前の姿勢。
    /// @param[in] current 今の姿勢。
    /// @param[in] h 経過時間 [s]。
    /// @return previous から current へ h 秒で回る角速度 [rad/s]。
    [[nodiscard]] FBZZ_PHYSICS_API math::Vector3 AngularVelocityFromDelta(const math::Quaternion& previous,
                                                         const math::Quaternion& current,
                                                         float                   h);

    /// @brief 一般化逆質量 w = 1/m + (r × n)ᵀ I⁻¹ (r × n)。
    /// @param[in] body 対象の剛体。null なら 0。
    /// @param[in] r 重心からアンカーへのワールドベクトル。
    /// @param[in] n 拘束の方向。単位ベクトル。
    /// @return 一般化逆質量 w。
    /// @note r は重心からアンカーへのワールドベクトル。body が null / 静的なら 0。
    [[nodiscard]] FBZZ_PHYSICS_API float GeneralizedInverseMass(const RigidBody*     body,
                                               const math::Vector3& r,
                                               const math::Vector3& n);

    /// @brief 位置拘束を 1 回解く。b に null を渡すと «動かない相手» になる (床・壁)。
    /// @param[in,out] a 動かす剛体。
    /// @param[in,out] b 相手の剛体。null なら動かない相手。
    /// @param[in] h substep の刻み [s]。
    /// @param[in] rA,rB     各剛体の重心からアンカーへのワールドベクトル。
    /// @param[in] correction A のアンカーが B のアンカーからずれている量 [m]。**A はこの向きと逆へ動く。**
    /// @param[in] compliance 0 で剛。単位は [m/N]。
    /// @param[in,out] lambda    この substep で蓄積した λ。拘束が持ち、ResetLambda で捨てる。
    /// @param[in] maxLambda λ の絶対値の上限 (0 以下で無制限)。クーロン摩擦は「接線の λ ≤ μ×法線の λ」なので、
    /// @note 法線側の λ に μ を掛けて渡せば「滑り出すまでは止まる」がそのまま書ける。
    /// @return 今回加えた Δλ。力に直すと Δλ/h² [N]。
    FBZZ_PHYSICS_API float SolvePositional(RigidBody* a, RigidBody* b,
                          const math::Vector3& rA, const math::Vector3& rB,
                          const math::Vector3& correction,
                          float compliance, float h, float& lambda,
                          float maxLambda = 0.0f);

    /// @brief 角度拘束を 1 回解く。b に null を渡すと «回らない相手» になる。
    /// @param[in,out] a 回す剛体。
    /// @param[in,out] b 相手の剛体。null なら回らない相手。
    /// @param[in] h substep の刻み [s]。
    /// @param[in,out] lambda この substep で蓄積した λ。
    /// @param[in] correction 軸 × 角度 [rad]。**A はこの向きと逆へ回る。**
    /// @param[in] compliance 0 で剛。単位は [rad/(N·m)]。
    /// @param[in] maxLambda  λ の絶対値の上限 (0 以下で無制限)。トルク上限 τ_max [N·m] を掛けたいなら
    /// @note τ_max·h² を渡す (λ/h² がトルクなので λ を切ることがそのままトルクを切ることに
    /// @note なる。上限に当たった関節は目標へ追従できなくなり back-drive する)。
    /// @return 今回加えた Δλ。トルクに直すと Δλ/h² [N·m]。
    FBZZ_PHYSICS_API float SolveAngular(RigidBody* a, RigidBody* b,
                       const math::Vector3& correction,
                       float compliance, float h, float& lambda,
                       float maxLambda = 0.0f);

    /// @brief 相対角速度を deltaOmega だけ変える。減衰・摩擦のような速度パスの補正で使う。
    /// @note a の角速度が -deltaOmega 側、b が +deltaOmega 側へ動く。
    /// @param[in,out] a 角速度を変える剛体。
    /// @param[in,out] b 相手の剛体。null なら «回らない相手» として扱う。
    /// @param[in] deltaOmega 変えたい相対角速度 [rad/s]。
    /// @param[in] maxImpulse 角力積の上限 [N·m·s]。0 以下で無制限。
    /// @note トルク上限 τ_max を掛けたいなら τ_max·h を渡す ─ 減衰も
    /// @note 関節が出す «力» なので、位置パスと同じ上限に従わないと、
    /// @note «出せないはずのトルクで荷重を支える» ことになる。
    FBZZ_PHYSICS_API void ApplyAngularVelocityChange(RigidBody* a, RigidBody* b,
                                    const math::Vector3& deltaOmega,
                                    float maxImpulse = 0.0f);

    /// @brief 接触点での相対速度を deltaV だけ変える。反発と動摩擦に使う。
    /// @note a の速度が -deltaV 側、b が +deltaV 側へ動く。b に null を渡すと «動かない相手»。
    /// @param[in,out] a 速度を変える剛体。
    /// @param[in,out] b 相手の剛体。null なら «動かない相手» として扱う。
    /// @param[in] rA,rB      各剛体の重心から接触点へのワールドベクトル。
    /// @param[in] deltaV 変えたい相対速度 [m/s]。
    /// @param[in] maxImpulse 力積の上限 [N·s]。0 以下で無制限。
    /// @note 動摩擦を «法線力積 × μ» で切るために使う。
    FBZZ_PHYSICS_API void ApplyVelocityChangeAtPoint(RigidBody* a, RigidBody* b,
                                    const math::Vector3& rA, const math::Vector3& rB,
                                    const math::Vector3& deltaV,
                                    float maxImpulse = 0.0f);

    /// @brief クォータニオンを «軸 × 角度» [rad] へ直す。常に短い方の弧を採る。
    /// @param[in] q 変換する姿勢。
    /// @return 回転ベクトル [rad]。
    [[nodiscard]] FBZZ_PHYSICS_API math::Vector3 RotationVector(const math::Quaternion& q);

    /// @brief q を «X 軸まわりのツイスト» と «残りのスイング» へ分解する (q = swing * twist)。
    /// @param[in] q 分解する姿勢。
    /// @param[out] swing X 軸以外へ振れる成分。
    /// @param[out] twist X 軸まわりのねじれ成分。
    FBZZ_PHYSICS_API void DecomposeSwingTwist(const math::Quaternion& q,
                             math::Quaternion&       swing,
                             math::Quaternion&       twist);
} // namespace fbzz::physics
