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
/// @brief ボディへ与える目標姿勢と目標速度。位置・回転は重み 0 で無効、1 で完全に追従する。
struct RagdollBodyTarget {
    RagdollDriveSpace space=RagdollDriveSpace::WORLD; ///< 目標の参照空間。PARENT は親ボディ基準、WORLD はワールド空間。
    math::Vector3 position; ///< 目標の重心位置 [m]。
    math::Vector3 velocity; ///< 目標の線速度 [m/s]。
    math::Vector3 angularVelocity; ///< 目標の角速度 [rad/s]。
    math::Quaternion rotation=math::Quaternion::Identity(); ///< 目標の回転。
    float positionWeight=1.0f; ///< 位置・速度の混合率 (0..1)。
    float rotationWeight=1.0f; ///< 回転の混合率 (0..1)。
};
/// @brief ボディの現在の運動状態と支持の有無。ボーンが無ければ valid=false の既定値。
struct RagdollBodyState {
    bool valid=false; ///< ボーンに対応するボディが存在すれば true。
    bool supported=false; ///< 自分以外の接触が上向き (内積 0.5 以上) か、地面に触れていれば true。
    float mass=0; ///< ボディの質量 [kg]。
    int contacts=0; ///< 現在の接触の数。
    math::Vector3 position; ///< 重心位置 (ワールド空間 [m])。
    math::Vector3 velocity; ///< 線速度 (ワールド空間 [m/s])。
    math::Vector3 angularVelocity; ///< 角速度 (ワールド空間 [rad/s])。
    math::Quaternion rotation=math::Quaternion::Identity(); ///< 姿勢 (ワールド空間)。
};
/// @brief ボディと別の形状との接触 1 件。接触が無ければ valid=false の既定値。
struct RagdollBodyContact {
    bool valid=false; ///< 指定した添字の接触が存在すれば true。
    bool self=false; ///< 相手が同じ Rig のボディなら true。
    bool dynamic=false; ///< 相手が静的でない剛体なら true。
    math::Vector3 point; ///< 接触点 (ワールド空間 [m])。
    math::Vector3 normal; ///< 接触法線。要求したボディから見て相手側へ向く。
    math::Vector3 otherVelocity; ///< 接触点での相手の速度 [m/s]。
    float penetration=0; ///< 貫入量 [m]。
    std::string otherBone; ///< 相手が同じ Rig のボディのとき、そのボーン名。それ以外は空。
};
/// @brief 重心と支持面から求める釣り合いの観測値。
/// @note CapturePointは一定重心高さの倒立振子による近似。捕捉可能性や自立の保証ではない。
struct RagdollBalanceState {
    bool valid=false; ///< ボディ質量があり、重心を計算できたら true。
    bool hasSupport=false; ///< 支持接触または地面があるとき true。
    bool captureValid=false; ///< CapturePoint を計算できたとき true (重心高さが十分あり重力が有効)。
    float mass=0; ///< 全ボディの質量の合計 [kg]。
    float centerMargin=0; ///< 重心を支持領域へ投影した点の余白 [m]。正なら内側、負なら外側。
    float captureMargin=0; ///< CapturePoint を支持領域へ投影した点の余白 [m]。符号は centerMargin と同じ。
    float gravity=0; ///< 重力加速度の大きさ [m/s^2]。
    float height=0; ///< 支持点から重心までの、上方向に沿った高さ [m]。
    int contacts=0; ///< 支持とみなした接触 (または地面) の数。
    math::Vector3 center; ///< 質量加重の重心 (ワールド空間 [m])。
    math::Vector3 velocity; ///< 質量加重の重心速度 (ワールド空間 [m/s])。
    math::Vector3 supportPoint; ///< 支持接触点の平均 (ワールド空間 [m])。
    math::Vector3 supportNormal; ///< 支持面の法線の平均 (正規化済み)。
    math::Vector3 supportVelocity; ///< 支持している相手の接触点速度の平均 [m/s]。
    math::Vector3 capturePoint; ///< 倒立振子で近似した捕捉点 (ワールド空間 [m])。
};
/// @brief 把持の現在状態。ボディに把持が無ければ既定値 (NONE) を返す。
struct RagdollGrabState {
    physics::XPBDGripStatus status=physics::XPBDGripStatus::NONE; ///< 把持の状態。HOLDING のとき把持中。
    math::Vector3 anchor; ///< ボディ側の把持点 (ワールド空間 [m])。
    math::Vector3 target; ///< 相手の剛体側の把持点 (ワールド空間 [m])。
    float force=0; ///< 把持が保持のために発生している力の大きさ [N]。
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
    /// @brief 代入は禁止する。把持や継続力の状態が重複するため。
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
    std::unique_ptr<Impl> m_impl; ///< Impl の実体。Rig への参照・目標・継続力・把持・接触除外を保持し、公開ヘッダーから隠す。
};
}
