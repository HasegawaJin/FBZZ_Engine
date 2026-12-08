/// @file    RagdollControls.hpp
/// @brief   ラグドールの部位操作・支持観測・把持の実行時API。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Scene/Ragdoll/RagdollProfile.hpp>
#include <Physics/Solver/XPBD/XPBDGrip.hpp>
#include <memory>
#include <string>
#include <string_view>

namespace fbzz::physics {
class XPBDSolver;
class World;
}
namespace fbzz::scene {
class RagdollRig;
struct RagdollBodyTarget {
    RagdollDriveSpace space=RagdollDriveSpace::WORLD;
    math::Vector3 position,velocity,angularVelocity;
    math::Quaternion rotation=math::Quaternion::Identity();
    float positionWeight=1.0f,rotationWeight=1.0f;
};
struct RagdollBodyState {
    bool valid=false,supported=false;
    float mass=0;
    int contacts=0;
    math::Vector3 position,velocity,angularVelocity;
    math::Quaternion rotation=math::Quaternion::Identity();
};
struct RagdollBodyContact {
    bool valid=false,self=false,dynamic=false;
    math::Vector3 point,normal,otherVelocity;
    float penetration=0;
    std::string otherBone;
};
/// @note CapturePointは一定重心高さの倒立振子による近似。捕捉可能性や自立の保証ではない。
struct RagdollBalanceState {
    bool valid=false,hasSupport=false,captureValid=false;
    float mass=0,centerMargin=0,captureMargin=0,gravity=0,height=0;
    int contacts=0;
    math::Vector3 center,velocity,supportPoint,supportNormal,supportVelocity,capturePoint;
};
struct RagdollGrabState {
    physics::XPBDGripStatus status=physics::XPBDGripStatus::NONE;
    math::Vector3 anchor,target;
    float force=0;
};

/// @brief Ragdoll の各ボディへの目標・力・把持を扱う操作の窓口。
/// @note 全操作はRig/Worldを所有するスレッド。Reset/再構築で目標・継続力・把持を破棄する。
class RagdollControls {
public:
    /// @brief 操作対象の Rig を指定して作る。
    /// @param[in,out] rig 操作する Rig。
    FBZZ_ENGINE_API explicit RagdollControls(RagdollRig& rig);
    /// @brief 操作の状態を破棄する。
    FBZZ_ENGINE_API ~RagdollControls();
    /// @brief コピーは禁止する。把持や継続力の状態が重複するため。
    RagdollControls(const RagdollControls&)=delete;
    RagdollControls& operator=(const RagdollControls&)=delete;
    /// @brief 目標・継続力・把持を破棄する。
    FBZZ_ENGINE_API void Reset();
    /// @brief 添字のボディに対応するボーン名を返す。
    /// @param[in] index ボディの添字。
    [[nodiscard]] FBZZ_ENGINE_API std::string BodyName(int index) const;
    /// @brief ボディの現在の状態を返す。
    /// @param[in] bone ボーン名。
    [[nodiscard]] FBZZ_ENGINE_API RagdollBodyState BodyState(std::string_view bone) const;
    /// @brief ボディの接触情報を返す。
    /// @param[in] bone ボーン名。
    /// @param[in] index 接触の添字。
    [[nodiscard]] FBZZ_ENGINE_API RagdollBodyContact Contact(std::string_view bone,int index) const;
    /// @brief ボディに現在適用中の駆動設定を取得する。
    /// @param[in] bone ボーン名。
    /// @param[out] out 駆動設定。
    /// @return 取得できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool BodyDrive(std::string_view bone,RagdollBodyDrive& out) const;
    /// @brief ボディの目標姿勢を設定する。
    /// @param[in] bone ボーン名。
    /// @param[in] target 目標。
    /// @return 設定できたら true。
    /// @note 目標位置は重心。位置・回転の混合率は0〜1、速度は同じ参照空間のm/s・rad/s。
    [[nodiscard]] FBZZ_ENGINE_API bool SetTarget(std::string_view bone,const RagdollBodyTarget& target);
    /// @brief ボディの目標を解除する。
    /// @param[in] bone ボーン名。
    /// @return 解除できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool ClearTarget(std::string_view bone);
    /// @brief すべてのボディの目標を解除する。
    FBZZ_ENGINE_API void ClearTargets();
    /// @brief ボディへ力積を加える。
    /// @param[in] bone ボーン名。
    /// @param[in] value 力積 [N·s]。
    /// @param[in] point 作用点。nullptr なら重心。
    /// @return 加えられたら true。
    /// @note point=nullptrは現在の重心。力積はN·s、角力積はN·m·s。失敗時は未変更。
    [[nodiscard]] FBZZ_ENGINE_API bool Impulse(std::string_view bone,const math::Vector3& value,const math::Vector3* point=nullptr);
    /// @brief ボディへ角力積を加える。
    /// @param[in] bone ボーン名。
    /// @param[in] value 角力積 [N·m·s]。
    /// @return 加えられたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool AngularImpulse(std::string_view bone,const math::Vector3& value);
    /// @brief ボディへ一定時間の継続力を加える。
    /// @param[in] bone ボーン名。
    /// @param[in] value 力 [N]。
    /// @param[in] seconds 作用させる時間 [s]。
    /// @param[in] point 作用点。nullptr なら重心。
    /// @return 加えられたら true。
    /// @note N・N·mと秒。継続力は残り時間だけ積分し、callback回数やsubstep数で力積を増やさない。
    [[nodiscard]] FBZZ_ENGINE_API bool Force(std::string_view bone,const math::Vector3& value,float seconds,const math::Vector3* point=nullptr);
    /// @brief ボディへ一定時間の継続トルクを加える。
    /// @param[in] bone ボーン名。
    /// @param[in] value トルク [N·m]。
    /// @param[in] seconds 作用させる時間 [s]。
    /// @return 加えられたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool Torque(std::string_view bone,const math::Vector3& value,float seconds);
    /// @brief 支持面に対する重心の釣り合いを求める。
    /// @param[in] padding 支持領域との余白 (margin) の計算に使う距離 [m]。0 以上。
    /// @param[in] minSupportDot 上方向との内積がこの値以上の接触だけを支持とみなす。0〜1。
    [[nodiscard]] FBZZ_ENGINE_API RagdollBalanceState Balance(float padding=0.02f,float minSupportDot=0.5f) const;
    /// @brief ボディを別の剛体へ把持させる。
    /// @param[in] bone ボーン名。
    /// @param[in,out] other 把持する相手の剛体。
    /// @param[in] point 把持点。
    /// @param[in] settings 把持の設定。
    /// @return 把持を開始できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool Grab(std::string_view bone,physics::RigidBody* other,const math::Vector3& point,const physics::XPBDGripSettings& settings);
    /// @brief ボディの把持を解除する。
    /// @param[in] bone ボーン名。
    /// @return 解除できたら true。
    [[nodiscard]] FBZZ_ENGINE_API bool Release(std::string_view bone);
    /// @brief すべての把持を解除する。
    FBZZ_ENGINE_API void ReleaseAll();
    /// @brief ボディの把持の状態を返す。
    /// @param[in] bone ボーン名。
    [[nodiscard]] FBZZ_ENGINE_API RagdollGrabState GrabState(std::string_view bone) const;
    /// @brief 把持が 1 つでもあるか返す。
    [[nodiscard]] FBZZ_ENGINE_API bool HasGrabs() const;
    /// @brief 把持対象との接触の除外を更新する。
    /// @param[in,out] world 物理ワールド。
    /// @note 動的な把持対象との接触は、最後の解除後も全形状が2cm以上離れるまで除外する。静的な支持面は除外しない。
    FBZZ_ENGINE_API void UpdateContactExclusions(physics::World& world);
    /// @brief 指定の剛体との接触を除外しているか返す。
    /// @param[in] body 確認する剛体。
    [[nodiscard]] FBZZ_ENGINE_API bool IgnoresContactsWith(const physics::RigidBody* body) const;
    /// @brief 継続力を積分して反映する。
    /// @param[in] h 刻み幅 [s]。
    /// @note Rigの予測後・接触生成前に継続力を反映する。
    FBZZ_ENGINE_API void IntegrateForces(float h);
    /// @brief 把持の拘束をソルバーへ登録する。
    /// @param[in,out] solver 登録先のソルバー。
    FBZZ_ENGINE_API void RegisterGrabs(physics::XPBDSolver& solver);
    /// @brief ボディの目標の参照空間を返す。
    /// @param[in] bone ボーン名。
    /// @param[in] fallback 目標が無いときの空間。
    [[nodiscard]] FBZZ_ENGINE_API RagdollDriveSpace Space(std::string_view bone,RagdollDriveSpace fallback) const;
    /// @brief 目標があれば、重みに応じて駆動の位置・回転・速度へ混ぜる。
    /// @param[in] bone ボーン名。
    /// @param[in,out] position 位置。
    /// @param[in,out] rotation 回転。
    /// @param[in,out] velocity 速度。
    /// @param[in,out] angular 角速度。
    FBZZ_ENGINE_API void BlendTarget(std::string_view bone,math::Vector3& position,math::Quaternion& rotation,
        math::Vector3& velocity,math::Vector3& angular) const;
private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
}
