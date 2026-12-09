/// @file    CollisionInfo.hpp
/// @brief   物理通知と接地制御が共有する非所有の接触情報。
/// @author  Hasegawa Jin
/// @date    2026-10-31
#pragma once
#include <Math/LinearAlgebra/Vector3.hpp>
namespace fbzz::scene {
class GameObject;
struct ColliderComponent;
/// @brief 衝突またはトリガーのイベントで Script へ渡す接触の情報。
struct CollisionInfo {
    GameObject* self = nullptr; ///< 受け取る側の個体。
    GameObject* other = nullptr; ///< 接触した相手の個体。
    const ColliderComponent* selfCollider = nullptr; ///< 受け取る側のコライダー。
    const ColliderComponent* otherCollider = nullptr; ///< 相手のコライダー。
    math::Vector3 contactNormal = math::Vector3::UP; ///< 接触面の法線 (ワールド空間、受け取る側から相手へ向く)。
    math::Vector3 contactPoint = math::Vector3::ZERO; ///< 接触点 (ワールド空間 [m])。
    float contactDepth = 0.0f; ///< 貫入の深さ [m]。

    /// @name 衝突の強さ
    /// @note コールバックは速度解決後に呼ばれるため、GetVelocity() は衝突後の値しか返さない。解決前の勢いはここに記録する。
    /// @note OnCollisionEnter でのみ意味を持つ (Stay / Exit では 0)。
    /// @{
    math::Vector3 relativeVelocity = math::Vector3::ZERO; ///< 接触点での相対速度 (self から見た other との差、角速度の寄与を含む)。
    float approachSpeed = 0.0f; ///< 法線方向の接近速度 [m/s]。正 = 近づいていた強さ。一定速度以上の衝突だけダメージにする判定に使う。
    float impactImpulse = 0.0f; ///< 解決で加わった法線インパルス (質量込み)。軽重で手応えを変えたいときは approachSpeed でなくこちらを見る。
    /// @}
};

} // namespace fbzz::scene
