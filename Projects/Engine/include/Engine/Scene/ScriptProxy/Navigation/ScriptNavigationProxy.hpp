/// @file    ScriptNavigationProxy.hpp
/// @brief   Script から NavMeshAgentComponent へ転送するショートハンド。
/// @author  Hasegawa Jin
/// @date    2026-06-17
#pragma once
#include <Engine/Api.hpp>

#include <Engine/Reflection/References/Entity.hpp>
#include <Math/LinearAlgebra/Vector3.hpp>

namespace fbzz::scene {

class Script;
class GameObject;

/// @brief Script から NavMeshAgentComponent へ転送するショートハンド。
struct ScriptNavigationProxy {
    Script* script = nullptr; ///< ナビゲーション操作で実行スコープを照合する、非所有の Script 参照。

    /// @brief NavMesh 上のパスを計算してその目的地へ移動を開始する。
    FBZZ_ENGINE_API void SetDestination(const math::Vector3& worldPos) const;
    /// @brief パスを完全に放棄して停止する (ResetPath 相当)。
    FBZZ_ENGINE_API void CancelPath() const;
    /// @brief パスは保持したまま移動・回転だけ一時停止する。
    FBZZ_ENGINE_API void Pause() const;
    /// @brief Pause() で止めた移動を同じパスから再開する。
    FBZZ_ENGINE_API void Resume() const;

    /// @brief target の現在位置を目的地として追跡し続ける (敵 AI のプレイヤー追跡等に使う)。
    /// @param[in] target 追跡する個体。
    /// @param[in] repathInterval 再パスの間隔 [s]。
    /// @note interval ごと、または target が一定距離動くたびに NavigationSystem が自動で再パスする。
    FBZZ_ENGINE_API void SetTarget(EntityID target, float repathInterval = 0.5f) const;
    /// @brief GameObject を指定して、その現在位置を目的地として追跡し続ける。
    /// @param[in] target 追跡する GameObject。
    /// @param[in] repathInterval 再パスの間隔 [s]。
    FBZZ_ENGINE_API void SetTarget(const GameObject& target, float repathInterval = 0.5f) const;
    /// @brief 追跡を解除する (現在のパスはそのまま、新たな再パスは行われなくなる)。
    FBZZ_ENGINE_API void ClearTarget() const;
    /// @brief SetTarget による追跡中か返す。
    FBZZ_ENGINE_API bool IsFollowingTarget() const;

    /// @brief agentTypeId が一致する NavMeshSurfaceComponent の再ベイクをリクエストする。
    FBZZ_ENGINE_API void BakeNavMesh() const;

    /// @brief 移動を一時停止中か返す。
    FBZZ_ENGINE_API bool IsPaused() const;
    /// @brief パスに沿って移動中か返す。
    FBZZ_ENGINE_API bool IsMoving() const;
    /// @brief 有効なパスを持っているか返す。
    FBZZ_ENGINE_API bool HasPath() const;
    /// @brief 目的地へ到達したか返す。
    FBZZ_ENGINE_API bool HasArrived() const;
    /// @brief 進めなくなっているか返す。
    FBZZ_ENGINE_API bool IsStuck() const;
    /// @brief パスの残りの距離 [m] を返す。
    FBZZ_ENGINE_API float GetRemainingDistance() const;
    /// @brief 現在の移動速度 [m/s] を返す。
    FBZZ_ENGINE_API math::Vector3 GetVelocity() const;

    /// @brief 最大移動速度を動的に変更する。
    FBZZ_ENGINE_API void  SetSpeed(float speed) const;
    /// @brief 最大移動速度を返す。
    FBZZ_ENGINE_API float GetSpeed() const;
    /// @brief 旋回速度 [deg/s] を動的に変更する。
    FBZZ_ENGINE_API void  SetAngularSpeed(float degPerSec) const;
    /// @brief 旋回速度 [deg/s] を返す。
    FBZZ_ENGINE_API float GetAngularSpeed() const;
    /// @return 現在の目的地。SetTarget() による追跡中は追跡先の最新パス目標になる。
    /// @note 目的地を持たないときは自身の現在位置ではなく Vector3::ZERO を返す (HasPath() で判別)。
    FBZZ_ENGINE_API math::Vector3 GetDestination() const;
    /// @brief 到達と見なす最終ウェイポイントからの距離 [m]。
    FBZZ_ENGINE_API float GetStoppingDistance() const;
    /// @brief 到達と見なす最終ウェイポイントからの距離を設定する。
    /// @param[in] distance 距離 [m]。
    FBZZ_ENGINE_API void  SetStoppingDistance(float distance) const;

    /// @brief 通過可能なエリアタイプのビットマスク (-1 = すべて)。
    FBZZ_ENGINE_API int  GetAreaMask() const;
    /// @brief 通過可能なエリアタイプのビットマスクを設定する。
    /// @param[in] mask ビットマスク (-1 ですべて)。
    FBZZ_ENGINE_API void SetAreaMask(int mask) const;

    /// @brief NavMeshSensorComponent (付いていれば) の検知結果を参照するショートハンド。
    FBZZ_ENGINE_API bool CanSeeTarget() const;
    /// @brief NavMeshSensorComponent が検知している対象を返す。無ければ nullptr。
    FBZZ_ENGINE_API GameObject* GetDetectedTarget() const;
};

} // namespace fbzz::scene
