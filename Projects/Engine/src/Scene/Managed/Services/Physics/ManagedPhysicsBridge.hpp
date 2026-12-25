/// @file    ManagedPhysicsBridge.hpp
/// @brief   C# 物理呼び出しの数値検証と非所有ヒットの Scene 対応。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#pragma once
#include <Engine/Api.hpp>

#include "Engine/Reflection/References/Entity.hpp"
#include "Engine/Scene/ManagedBridgeAbi.hpp"
#include "Engine/Scene/Hierarchy/Transform.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace fbzz::physics {
class Collider;
class World;
class RigidBody;
}
namespace fbzz::scene {
class GameObject;
class Scene;
struct RigidBodyComponent;

namespace managed_detail {
struct ManagedServiceCall;
struct ManagedServiceResult;

/// @note object は呼び出し中だけ有効な非所有参照。永続 GUID と opaque ID の wire 化は Runtime が担当する。
struct ManagedPhysicsHit {
    GameObject* object = nullptr;
    math::Vector3 point = math::Vector3::ZERO;
    math::Vector3 normal = math::Vector3::ZERO;
    float distance = 0.0f;
};

/// @brief 前の照会で見つけた Collider の所有者。同じ形状へ当たり続ける照会が、全件を探し直さずに済むようにする手がかり。
/// @note そのまま答えに使わない。verify で、今もその個体が有効な形状として持っているかを毎回確かめる。
struct ColliderOwnerHint {
    /// @brief entity が今も source を有効な形状として持っていれば、その個体を返す。持っていなければ nullptr。
    using Verify = GameObject* (*)(Scene& scene, EntityID entity, const physics::Collider* source);

    const physics::Collider* source = nullptr; ///< 照合だけに使う形状のアドレス。参照先は読まない。
    EntityID entity; ///< その形状を持っていた個体。
    Verify verify = nullptr; ///< 形状の種類に合う確かめ方。
};

/// @brief 形状のアドレスで枠を選ぶ手がかりの表。枠が重なれば新しい方で上書きする。
/// @note 枠の数は、車輪が同時に踏む形状の数より十分に大きい 2 の累乗。
using ColliderOwnerHints = std::array<ColliderOwnerHint, 256>;

/// @note main thread の Play callback 専用。caller・Scene・Entity 寿命の検証は Runtime が行う。
class ManagedPhysicsBridge {
public:
    /// @return body 不在・無効化は NOT_FOUND。変更は fixedUpdate のみ、失敗時の剛体と Transform は未変更。
    FBZZ_ENGINE_API ManagedBridgeStatus RunBody(GameObject& target, const ManagedBridgeRequest& request,
        ManagedBridgeReply& reply, bool fixedUpdate);

    /// @note 重力とレイヤー行列は読み取りだけ公開する。レイヤーは 0..31 の整数。
    FBZZ_ENGINE_API ManagedBridgeStatus RunWorld(const physics::World& world, const ManagedBridgeRequest& request,
        ManagedBridgeReply& reply);

    /// @return 成功時だけ hits を置き換える。RaycastAll は shape ごと、OverlapSphere は GameObject ごとに返す。
    /// @note 現在の Scene に属する active / enabled Collider だけを World の確定姿勢で検索する。
    FBZZ_ENGINE_API ManagedBridgeStatus Query(Scene& scene, const physics::World& world, const ManagedBridgeRequest& request,
        std::vector<ManagedPhysicsHit>& hits, GameObject* ignored = nullptr);

    /// @note 共通サービス packet から検証済みの値引数を受け取る。変更は FixedUpdate のみ。
    /// @param[in] call 呼び出しの入力。call.request.index が property の番号。
    FBZZ_ENGINE_API ManagedBridgeStatus RunCollider(const ManagedServiceCall& call, uint32_t kind, bool writing, ManagedServiceResult& result);
    FBZZ_ENGINE_API ManagedBridgeStatus RunRotation(GameObject& target, bool writing, std::span<const float> values,
        ManagedServiceResult& result, bool fixedUpdate);
    /// @param[in] call 呼び出しの入力。call.request.index が命令の番号。
    FBZZ_ENGINE_API ManagedBridgeStatus RunColliderCommand(const ManagedServiceCall& call, uint32_t kind, ManagedServiceResult& result);
    /// @note body を持たない navigation 用 world 移動。body があるときは FixedUpdate の既存 teleport を使う。
    FBZZ_ENGINE_API ManagedBridgeStatus MoveWorld(GameObject& target, const math::Vector3& position, bool fixedUpdate);

private:
    FBZZ_ENGINE_API ManagedBridgeStatus TeleportBody(GameObject& target, RigidBodyComponent& component, physics::RigidBody& body,
        physics::RigidBody& candidate);
    FBZZ_ENGINE_API ManagedBridgeStatus ApplyBodyChange(GameObject& target, const ManagedBridgeRequest& request, RigidBodyComponent& component,
        physics::RigidBody& body);
    FBZZ_ENGINE_API bool PrepareTeleport(GameObject& target, const math::Vector3& position, const math::Quaternion* rotation = nullptr);
    FBZZ_ENGINE_API Transform* Shadow(GameObject& target);
    FBZZ_ENGINE_API bool Update(GameObject& target);
    FBZZ_ENGINE_API bool Synchronize(GameObject& target);
    FBZZ_ENGINE_API void CommitTransforms();

    std::vector<Transform> m_shadow;
    std::vector<uint32_t> m_epochs;
    std::vector<GameObject*> m_ancestors;
    std::vector<GameObject*> m_queue;
    uint32_t m_epoch = 0;
    ColliderOwnerHints m_ownerHints{}; ///< 照会をまたいで残す、形状の所有者の手がかり。
    std::vector<ManagedPhysicsHit> m_queryHits; ///< 照会の結果を組み立てる作業領域。確保した容量だけを使い回し、照会の外では常に空。
};

} // namespace managed_detail
} // namespace fbzz::scene
