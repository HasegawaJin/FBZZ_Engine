/// @file    ManagedPhysicsBridge.cpp
/// @brief   剛体のコピー検証と Scene に属する Collider の安全な検索。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include "ManagedPhysicsBridge.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServicesBridge.hpp"
#include "Engine/Scene/Components/Physics/ColliderComponent.hpp"
#include "Engine/Scene/Components/Physics/RigidBodyComponent.hpp"
#include "Engine/Scene/Components/Physics/WheelColliderComponent.hpp"
#include "Engine/Scene/Scene.hpp"
#include "Engine/Scene/Systems/Transform/TransformSystem.hpp"
#include "Math/Scalar/MathUtils.hpp"
#include "Physics/World/World.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptColliderProxy.hpp>
#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstring>
#include <functional>
#include <optional>
#include <unordered_map>
#include <unordered_set>

namespace fbzz::scene::managed_detail {
namespace {

static_assert(sizeof(math::Vector3) == 12);

bool Normalizable(const math::Quaternion& value)
{
    const float length = value.Length();
    return IsFinite(value) && std::isfinite(length) && !math::NearlyZero(length);
}

bool Invertible(const math::Quaternion& value)
{
    const float normSq = value.x * value.x + value.y * value.y + value.z * value.z + value.w * value.w;
    return IsFinite(value) && std::isfinite(normSq) && !math::NearlyZero(normSq);
}

bool IsFinite(const Transform& value)
{
    return IsFinite(value.position) && IsFinite(value.rotation) && IsFinite(value.scale)
        && IsFinite(value.worldPosition) && IsFinite(value.worldRotation) && IsFinite(value.worldScale);
}

bool Near(float actual, float expected)
{
    return std::abs(actual - expected) <= math::EPSILON * std::max(1.0f, std::abs(expected));
}

bool Near(const math::Vector3& actual, const math::Vector3& expected)
{
    return Near(actual.x, expected.x) && Near(actual.y, expected.y) && Near(actual.z, expected.z);
}

math::Vector3 Vector(const ManagedBridgeRequest& request) { return {request.x, request.y, request.z}; }

math::Vector3 InputVector(const ManagedBridgeRequest& request)
{
    math::Vector3 result;
    std::memcpy(&result, request.input, sizeof(result));
    return result;
}

ManagedBridgeStatus ReplyVector(ManagedBridgeReply& reply, const math::Vector3& value)
{
    if (!IsFinite(value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    reply.valueKind = ManagedValueKind::VECTOR3;
    reply.x = value.x;
    reply.y = value.y;
    reply.z = value.z;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ReplyScalar(ManagedBridgeReply& reply, float value)
{
    if (!std::isfinite(value)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    reply.valueKind = ManagedValueKind::FLOAT;
    reply.x = value;
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ReplyFlag(ManagedBridgeReply& reply, bool value)
{
    reply.valueKind = ManagedValueKind::BOOL;
    reply.integer = value ? 1 : 0;
    return ManagedBridgeStatus::OK;
}

/// @brief 質量と静的フラグの書き込み。質量は有限で非負、静的フラグは 0 か 1 でなければならない。
bool ApplyMassWrite(physics::RigidBody& body, const ManagedBridgeRequest& request)
{
    if (static_cast<ManagedPhysicsBodyValue>(request.index) == ManagedPhysicsBodyValue::MASS) {
        if (!std::isfinite(request.x) || request.x < 0.0f || (request.x > 0.0f && !std::isfinite(1.0f / request.x))) {
            return false;
        }
        body.SetMass(request.x);
        return true;
    }
    if (request.x != 0.0f && request.x != 1.0f) {
        return false;
    }
    body.m_isStatic = request.x == 1.0f;
    body.SetMass(body.GetMass());
    return true;
}
/// @brief 抵抗・CCD 半径・流れの結合係数の書き込み。値は有限で非負でなければならない。
bool ApplyNonNegativeWrite(physics::RigidBody& body, const ManagedBridgeRequest& request)
{
    if (!std::isfinite(request.x) || request.x < 0.0f) {
        return false;
    }
    switch (static_cast<ManagedPhysicsBodyValue>(request.index)) {
    case ManagedPhysicsBodyValue::LINEAR_DRAG:
        body.m_linearDrag = request.x;
        break;
    case ManagedPhysicsBodyValue::ANGULAR_DRAG:
        body.m_angularDrag = request.x;
        break;
    case ManagedPhysicsBodyValue::CCD_RADIUS:
        body.m_ccdRadius = request.x;
        break;
    default:
        body.SetFlowCoupling(request.x);
        break;
    }
    return true;
}
/// @brief CCD・重力・スリープの許可の書き込み。値は 0 か 1 でなければならない。
bool ApplyToggleWrite(physics::RigidBody& body, const ManagedBridgeRequest& request)
{
    if (request.x != 0.0f && request.x != 1.0f) {
        return false;
    }
    const bool enabled = request.x == 1.0f;
    switch (static_cast<ManagedPhysicsBodyValue>(request.index)) {
    case ManagedPhysicsBodyValue::USE_CCD:
        body.m_useCCD = enabled;
        break;
    case ManagedPhysicsBodyValue::USE_GRAVITY:
        body.m_useGravity = enabled;
        break;
    default:
        body.m_allowSleeping = enabled;
        if (!body.m_allowSleeping) {
            body.WakeUp();
        }
        break;
    }
    return true;
}

bool ApplyWrite(physics::RigidBody& body, const ManagedBridgeRequest& request)
{
    switch (static_cast<ManagedPhysicsBodyValue>(request.index)) {
    case ManagedPhysicsBodyValue::VELOCITY:
        if (!IsFinite(Vector(request))) {
            return false;
        }
        body.SetVelocity(Vector(request));
        return true;
    case ManagedPhysicsBodyValue::ANGULAR_VELOCITY:
        if (!IsFinite(Vector(request))) {
            return false;
        }
        body.SetAngularVelocity(Vector(request));
        return true;
    case ManagedPhysicsBodyValue::MASS:
    case ManagedPhysicsBodyValue::IS_STATIC:
        return ApplyMassWrite(body, request);
    case ManagedPhysicsBodyValue::GRAVITY_SCALE:
        if (!std::isfinite(request.x)) {
            return false;
        }
        body.m_gravityScale = request.x;
        return true;
    case ManagedPhysicsBodyValue::LINEAR_DRAG:
    case ManagedPhysicsBodyValue::ANGULAR_DRAG:
    case ManagedPhysicsBodyValue::CCD_RADIUS:
    case ManagedPhysicsBodyValue::FLOW_COUPLING:
        return ApplyNonNegativeWrite(body, request);
    case ManagedPhysicsBodyValue::LOCAL_TIME_SCALE:
        if (!std::isfinite(request.x) || request.x < 0.0f || request.x > 8.0f) {
            return false;
        }
        body.m_timeScale = request.x;
        return true;
    case ManagedPhysicsBodyValue::USE_CCD:
    case ManagedPhysicsBodyValue::USE_GRAVITY:
    case ManagedPhysicsBodyValue::ALLOW_SLEEPING:
        return ApplyToggleWrite(body, request);
    default:
        return false;
    }
}

bool ApplyCommand(physics::RigidBody& body, const ManagedBridgeRequest& request)
{
    if (!IsFinite(Vector(request))) {
        return false;
    }
    const physics::AxisLock axes{(request.flags & 1u) != 0, (request.flags & 2u) != 0, (request.flags & 4u) != 0};
    switch (static_cast<ManagedPhysicsBodyCommand>(request.index)) {
    case ManagedPhysicsBodyCommand::FORCE:
        body.ApplyForce(Vector(request));
        return true;
    case ManagedPhysicsBodyCommand::IMPULSE:
        body.ApplyImpulse(Vector(request));
        return true;
    case ManagedPhysicsBodyCommand::TORQUE:
        body.ApplyTorque(Vector(request));
        return true;
    case ManagedPhysicsBodyCommand::ANGULAR_IMPULSE:
        body.ApplyAngularImpulse(Vector(request));
        return true;
    case ManagedPhysicsBodyCommand::FORCE_AT_POINT: {
        const math::Vector3 point = InputVector(request);
        if (!IsFinite(point)) {
            return false;
        }
        body.ApplyForceAtPoint(Vector(request), point);
        return true;
    }
    case ManagedPhysicsBodyCommand::POINT_IMPULSE: {
        const math::Vector3 point = InputVector(request);
        if (!IsFinite(point)) {
            return false;
        }
        body.ApplyImpulseAtPoint(Vector(request), point);
        return true;
    }
    case ManagedPhysicsBodyCommand::WAKE:
        body.WakeUp();
        return true;
    case ManagedPhysicsBodyCommand::SLEEP:
        body.Sleep();
        return true;
    case ManagedPhysicsBodyCommand::FREEZE_POSITION:
        body.SetFreezePosition(axes);
        return true;
    case ManagedPhysicsBodyCommand::FREEZE_ROTATION:
        body.SetFreezeRotation(axes);
        return true;
    case ManagedPhysicsBodyCommand::TELEPORT:
        body.SetPosition(Vector(request));
        return true;
    default:
        return false;
    }
}

/// @brief ボディの値を種類ごとに読み取って reply へ詰める。
ManagedBridgeStatus ReadBodyValue(ManagedBridgeReply& reply, ManagedPhysicsBodyValue selector, RigidBodyComponent& component, physics::RigidBody& body)
{
    switch (selector) {
    case ManagedPhysicsBodyValue::VELOCITY:
        return ReplyVector(reply, body.GetVelocity());
    case ManagedPhysicsBodyValue::ANGULAR_VELOCITY:
        return ReplyVector(reply, body.GetAngularVelocity());
    case ManagedPhysicsBodyValue::POSITION:
        return ReplyVector(reply, body.GetPosition());
    case ManagedPhysicsBodyValue::MASS:
        return ReplyScalar(reply, body.GetMass());
    case ManagedPhysicsBodyValue::GRAVITY_SCALE:
        return ReplyScalar(reply, body.m_gravityScale);
    case ManagedPhysicsBodyValue::IS_STATIC:
        return ReplyFlag(reply, body.IsStatic());
    case ManagedPhysicsBodyValue::IS_SLEEPING:
        return ReplyFlag(reply, body.IsSleeping());
    case ManagedPhysicsBodyValue::LINEAR_DRAG:
        return ReplyScalar(reply, body.m_linearDrag);
    case ManagedPhysicsBodyValue::ANGULAR_DRAG:
        return ReplyScalar(reply, body.m_angularDrag);
    case ManagedPhysicsBodyValue::CCD_RADIUS:
        return ReplyScalar(reply, body.m_ccdRadius);
    case ManagedPhysicsBodyValue::LOCAL_TIME_SCALE:
        return ReplyScalar(reply, body.m_timeScale);
    case ManagedPhysicsBodyValue::FLOW_COUPLING:
        return ReplyScalar(reply, component.flowCoupling);
    case ManagedPhysicsBodyValue::USE_CCD:
        return ReplyFlag(reply, body.m_useCCD);
    case ManagedPhysicsBodyValue::USE_GRAVITY:
        return ReplyFlag(reply, body.m_useGravity);
    case ManagedPhysicsBodyValue::ALLOW_SLEEPING:
        return ReplyFlag(reply, body.m_allowSleeping);
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
}

using ColliderOwners = std::unordered_map<const physics::Collider*, GameObject*>;

/// @brief entity が今も source を有効な形状として持っていれば、その個体を返す。持っていなければ nullptr。
/// @param[in] entity 確かめる個体。すでに失効した ID でもよい。
/// @param[in] source 照合する形状のアドレス。参照先は読まない。
template<typename T>
GameObject* OwnerHoldingCollider(Scene& scene, EntityID entity, const physics::Collider* source)
{
    const T* component = scene.GetComponent<T>(entity);
    if (!component || !component->enabled || component->collider.get() != source) {
        return nullptr;
    }
    GameObject* object = scene.GetGameObject(entity);
    return object && object->activeInHierarchy() ? object : nullptr;
}
/// @note 入力の照会や所有者の返却に先立ち、借用アドレスを現在所有している形状と照合する。
/// @param[out] hint 見つけた所有者の手がかり。見つからなければ変えない。
template<typename T>
GameObject* FindColliderOwner(Scene& scene, const physics::Collider* source, ColliderOwnerHint& hint)
{
    for (EntityID id : scene.GetEntities<T>()) {
        if (GameObject* owner = OwnerHoldingCollider<T>(scene, id, source)) {
            hint = {source, id, &OwnerHoldingCollider<T>};
            return owner;
        }
    }
    return nullptr;
}
/// @note 先に見つかった形状の種類を採用する。検索の順序は型の並びのとおり。
template<typename... T>
GameObject* FindFirstColliderOwner(Scene& scene, const physics::Collider* source, ColliderOwnerHint& hint)
{
    GameObject* owner = nullptr;
    ((owner = FindColliderOwner<T>(scene, source, hint)) || ...);
    return owner;
}
/// @param[out] hint 見つけた所有者の手がかり。見つからなければ変えない。
GameObject* FindQueryColliderOwner(Scene& scene, const physics::Collider* source, ColliderOwnerHint& hint)
{
    return FindFirstColliderOwner<AabbColliderComponent, BoxColliderComponent, SphereColliderComponent, CapsuleColliderComponent,
        CylinderColliderComponent, MeshColliderComponent, ConvexHullColliderComponent, TerrainColliderComponent>(scene, source, hint);
}
template<typename T>
void CollectColliderOwners(Scene& scene, ColliderOwners& owners)
{
    for (EntityID id : scene.GetEntities<T>()) {
        const T* component = scene.GetComponent<T>(id);
        if (!component || !component->enabled || !component->collider) {
            continue;
        }
        GameObject* object = scene.GetGameObject(id);
        if (object && object->activeInHierarchy()) {
            owners.emplace(component->collider.get(),object);
        }
    }
}
/// @note 全件・重複照会やレイ候補が極端に多い場合は、シーンの GameObject 全体を走査せず O(コンポーネント数) で収集する。
void CollectQueryColliderOwners(Scene& scene, ColliderOwners& owners)
{
    const profiler::ProfileScope ownersBuildScope(profiler::ProfilerMarker{"ManagedPhysicsBridge::Query.OwnersBuild", "PhysicsQuery"});
    CollectColliderOwners<AabbColliderComponent>(scene, owners);
    CollectColliderOwners<BoxColliderComponent>(scene, owners);
    CollectColliderOwners<SphereColliderComponent>(scene, owners);
    CollectColliderOwners<CapsuleColliderComponent>(scene, owners);
    CollectColliderOwners<CylinderColliderComponent>(scene, owners);
    CollectColliderOwners<MeshColliderComponent>(scene, owners);
    CollectColliderOwners<ConvexHullColliderComponent>(scene, owners);
    CollectColliderOwners<TerrainColliderComponent>(scene, owners);
}

template<typename T>
bool OwnsCollider(GameObject& object, const physics::Collider* source)
{
    const T* component = object.GetComponent<T>();
    return component && component->collider.get() == source;
}

/// @note Scene による所有確認は Engine 側で行う。比較が終わるまで借用 pointer の参照先を読まない。
const physics::Collider* LiveInertiaSource(GameObject& target, const physics::Collider* source)
{
    if (!source || !target.GetScene()) {
        return nullptr;
    }
    for (GameObject& object : target.GetScene()->GameObjects())
        if (OwnsCollider<AabbColliderComponent>(object, source) || OwnsCollider<BoxColliderComponent>(object, source)
            || OwnsCollider<SphereColliderComponent>(object, source) || OwnsCollider<CapsuleColliderComponent>(object, source)
            || OwnsCollider<CylinderColliderComponent>(object, source) || OwnsCollider<MeshColliderComponent>(object, source)
            || OwnsCollider<ConvexHullColliderComponent>(object, source) || OwnsCollider<TerrainColliderComponent>(object, source)) {
            return source;
        }
    return nullptr;
}

/// @note 形状を再生成する前に、同じ Scene の剛体が借用中の旧形状を手放す。次回同期で新形状が設定される。
void ReleaseInertiaSource(GameObject& target, const physics::Collider* source)
{
    if (!source || !target.GetScene()) {
        return;
    }
    for (GameObject& object : target.GetScene()->GameObjects())
        if (auto* component = object.GetComponent<RigidBodyComponent>(); component && component->rigidBody
            && component->rigidBody->GetInertiaCollider() == source) {
            component->rigidBody->SetInertiaFromCollider(nullptr);
        }
}

ColliderComponent* SelectCollider(GameObject& target, uint32_t kind)
{
    switch (kind) {
    case 2:
        return target.GetComponent<BoxColliderComponent>();
    case 3:
        return target.GetComponent<SphereColliderComponent>();
    case 4:
        return target.GetComponent<CapsuleColliderComponent>();
    case 15:
        return target.GetComponent<CylinderColliderComponent>();
    case 16:
        return target.GetComponent<AabbColliderComponent>();
    case 17:
        return target.GetComponent<MeshColliderComponent>();
    case 18:
        return target.GetComponent<ConvexHullColliderComponent>();
    case 19:
        return target.GetComponent<TerrainColliderComponent>();
    default:
        return nullptr;
    }
}

bool ShapeBoundsFinite(const GameObject& target, const math::Vector3& extent)
{
    const auto& pose = target.transform;
    const math::Vector3 scaled{extent.x * std::abs(pose.worldScale.x), extent.y * std::abs(pose.worldScale.y), extent.z * std::abs(pose.worldScale.z)};
    const float radius = scaled.Length();
    return IsFinite(pose) && Normalizable(pose.worldRotation) && IsFinite(extent) && std::isfinite(extent.LengthSq())
        && IsFinite(scaled) && std::isfinite(radius) && IsFinite(pose.worldPosition + math::Vector3{radius, radius, radius})
        && IsFinite(pose.worldPosition - math::Vector3{radius, radius, radius});
}

}

Transform* ManagedPhysicsBridge::Shadow(GameObject& target)
{
    const uint32_t index = target.GetID().index;
    if (index >= m_shadow.size()) {
        return nullptr;
    }
    if (m_epochs[index] != m_epoch) {
        m_shadow[index] = target.transform;
        m_epochs[index] = m_epoch;
    }
    return &m_shadow[index];
}

bool ManagedPhysicsBridge::Update(GameObject& target)
{
    Transform* value = Shadow(target);
    GameObject* parent = target.GetParent();
    const Transform* parentValue = parent ? Shadow(*parent) : nullptr;
    if (!value || (parent && !parentValue) || !IsFinite(value->position)
        || !IsFinite(value->scale) || !Normalizable(value->rotation)) {
        return false;
    }
    if (parentValue && (!IsFinite(parentValue->worldPosition) || !IsFinite(parentValue->worldScale)
        || !Normalizable(parentValue->worldRotation) || !Normalizable(parentValue->worldRotation * value->rotation))) {
        return false;
    }
    UpdateWorldTransform(*value, parentValue);
    return IsFinite(*value);
}

bool ManagedPhysicsBridge::Synchronize(GameObject& target)
{
    Scene* scene = target.GetScene();
    if (!scene) {
        return false;
    }
    const size_t slots = scene->EntitySlotCount();
    m_ancestors.clear();
    for (GameObject* parent = target.GetParent(); parent; parent = parent->GetParent()) {
        if (m_ancestors.size() >= slots || parent->GetScene() != scene
            || scene->GetGameObject(parent->GetID()) != parent) {
            return false;
        }
        m_ancestors.push_back(parent);
    }
    for (auto it = m_ancestors.rbegin(); it != m_ancestors.rend(); ++it)
        if (!Update(**it)) {
            return false;
        }
    m_queue.clear();
    m_queue.push_back(&target);
    for (size_t index = 0; index < m_queue.size(); ++index) {
        GameObject& object = *m_queue[index];
        if (object.GetScene() != scene || scene->GetGameObject(object.GetID()) != &object || !Update(object)) {
            return false;
        }
        for (int child = 0; child < object.GetChildCount(); ++child)
            if (GameObject* value = object.GetChild(child)) {
                if (m_queue.size() >= slots || value->GetParent() != &object) {
                    return false;
                }
                m_queue.push_back(value);
            }
    }
    return true;
}

bool ManagedPhysicsBridge::PrepareTeleport(GameObject& target, const math::Vector3& position, const math::Quaternion* rotation)
{
    if (!target.GetScene()) {
        return false;
    }
    const size_t slots = target.GetScene()->EntitySlotCount();
    if (m_shadow.size() != slots) {
        m_shadow.resize(slots);
        m_epochs.resize(slots);
    }
    if (++m_epoch == 0) {
        std::fill(m_epochs.begin(), m_epochs.end(), 0);
        m_epoch = 1;
    }
    if (!Synchronize(target)) {
        return false;
    }
    Transform* value = Shadow(target);
    const math::Quaternion localRotation = value->rotation;
    const math::Vector3 localScale = value->scale;
    GameObject* parent = target.GetParent();
    const Transform* parentValue = parent ? Shadow(*parent) : nullptr;
    if (parentValue) {
        if (!Invertible(parentValue->worldRotation)) {
            return false;
        }
        const math::Quaternion inverse = parentValue->worldRotation.Inverse();
        const math::Vector3 offset = position - parentValue->worldPosition;
        const math::Vector3 localOffset = inverse * offset;
        if (!IsFinite(inverse) || !Normalizable(inverse * (rotation ? *rotation : value->worldRotation))
            || !IsFinite(offset) || !IsFinite(localOffset)) {
            return false;
        }
        // 零スケールの表現可否は親の原点から測る。大きな絶対座標で許容誤差を拡大しない。
        if ((std::abs(parentValue->worldScale.x) <= math::EPSILON && std::abs(localOffset.x) > math::EPSILON)
            || (std::abs(parentValue->worldScale.y) <= math::EPSILON && std::abs(localOffset.y) > math::EPSILON)
            || (std::abs(parentValue->worldScale.z) <= math::EPSILON && std::abs(localOffset.z) > math::EPSILON)) {
            return false;
        }
    }
    SetWorldPose(*value, parentValue, position, rotation ? *rotation : value->worldRotation, value->worldScale);
    if (!IsFinite(*value)) {
        return false;
    }
    if (!rotation) {
        value->rotation = localRotation;
    }
    value->scale = localScale;
    if (!Synchronize(target) || !Near(value->worldPosition, position)) {
        return false;
    }
    // 子孫の動的剛体は次の既存 PhysicsSystem 同期で外部姿勢変更として処理する。
    return Normalizable(value->worldRotation);
}

void ManagedPhysicsBridge::CommitTransforms()
{
    for (GameObject* object : m_ancestors) {
        object->transform = *Shadow(*object);
    }
    for (GameObject* object : m_queue) {
        object->transform = *Shadow(*object);
    }
}

namespace {
/// @brief 剛体の要求の flags と入力の大きさが、要求の種類に合っているかを返す。
bool IsBodyRequestShapeValid(const ManagedBridgeRequest& request, bool command)
{
    const bool atPoint = command && (request.index == static_cast<uint32_t>(ManagedPhysicsBodyCommand::FORCE_AT_POINT)
        || request.index == static_cast<uint32_t>(ManagedPhysicsBodyCommand::POINT_IMPULSE));
    const bool freeze = command && (request.index == static_cast<uint32_t>(ManagedPhysicsBodyCommand::FREEZE_POSITION)
        || request.index == static_cast<uint32_t>(ManagedPhysicsBodyCommand::FREEZE_ROTATION));
    const bool validFlags = freeze ? (request.flags & ~7u) == 0 : request.flags == 0;
    const bool validInput = atPoint ? request.inputBytes == 12 && request.input : request.inputBytes == 0;
    return validFlags && validInput;
}
/// @brief 質量と静的フラグの書き込みか。慣性を形状から再計算する対象。
bool RefreshesInertia(const ManagedBridgeRequest& request, bool writing)
{
    return writing && (request.index == static_cast<uint32_t>(ManagedPhysicsBodyValue::MASS)
        || request.index == static_cast<uint32_t>(ManagedPhysicsBodyValue::IS_STATIC));
}
}
/// @brief 剛体の位置を瞬間移動させる。Transform の階層が表現できるときだけ、剛体と Transform を更新する。
ManagedBridgeStatus ManagedPhysicsBridge::TeleportBody(GameObject& target, RigidBodyComponent& component, physics::RigidBody& body,
    physics::RigidBody& candidate)
{
    if (!PrepareTeleport(target, candidate.GetPosition())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const Transform* value = Shadow(target);
    candidate.SetRotation(value->worldRotation);
    if (!candidate.IsFiniteState()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    body.SetPosition(candidate.GetPosition());
    body.SetRotation(value->worldRotation);
    CommitTransforms();
    component.ResetPhysicsSyncState(target.transform.worldPosition, body.GetRotation());
    return ManagedBridgeStatus::OK;
}
/// @brief 書き込みとコマンドを、コピーへ先に適用して検証し、妥当なときだけ実体へ反映する。
ManagedBridgeStatus ManagedPhysicsBridge::ApplyBodyChange(GameObject& target, const ManagedBridgeRequest& request, RigidBodyComponent& component,
    physics::RigidBody& body)
{
    const bool writing = request.op == ManagedBridgeOp::PHYSICS_BODY_WRITE;
    physics::RigidBody candidate = body;
    const bool refreshInertia = RefreshesInertia(request, writing);
    const physics::Collider* inertiaSource = refreshInertia ? LiveInertiaSource(target, body.GetInertiaCollider()) : nullptr;
    if (refreshInertia) {
        candidate.SetInertiaFromCollider(inertiaSource);
    }
    if (!(writing ? ApplyWrite(candidate, request) : ApplyCommand(candidate, request)) || !candidate.IsFiniteState()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (request.op == ManagedBridgeOp::PHYSICS_BODY_COMMAND && request.index == static_cast<uint32_t>(ManagedPhysicsBodyCommand::TELEPORT)) {
        return TeleportBody(target, component, body, candidate);
    }
    // 候補で検証した同一操作を現在の実体へ一度だけ実行し、World に保持された body pointer を維持する。
    if (refreshInertia) {
        body.SetInertiaFromCollider(inertiaSource);
    }
    if (writing) {
        ApplyWrite(body, request);
    } else {
        ApplyCommand(body, request);
    }
    if (writing && request.index == static_cast<uint32_t>(ManagedPhysicsBodyValue::FLOW_COUPLING)) {
        component.flowCoupling = request.x;
    }
    return ManagedBridgeStatus::OK;
}
ManagedBridgeStatus ManagedPhysicsBridge::RunBody(GameObject& target, const ManagedBridgeRequest& request,
    ManagedBridgeReply& reply, bool fixedUpdate)
{
    // op から読み取り・書き込み・コマンドを判別し、対象と flags を検査する。
    const bool reading = request.op == ManagedBridgeOp::PHYSICS_BODY_READ;
    const bool command = request.op == ManagedBridgeOp::PHYSICS_BODY_COMMAND;
    if (!reading && request.op != ManagedBridgeOp::PHYSICS_BODY_WRITE && !command) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!target.IsValid()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (!IsBodyRequestShapeValid(request, command)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 対象の RigidBody を取り出す。
    RigidBodyComponent* component = target.GetComponent<RigidBodyComponent>();
    physics::RigidBody* body = component ? component->rigidBody.get() : nullptr;
    // 読み取りは、ボディの値を結果へ詰める。
    if (reading) {
        const auto selector = static_cast<ManagedPhysicsBodyValue>(request.index);
        // ボディの有無と有効状態は、ボディが無くても答える。
        if (selector == ManagedPhysicsBodyValue::EXISTS) {
            return ReplyFlag(reply, body != nullptr);
        }
        if (selector == ManagedPhysicsBodyValue::ENABLED) {
            return ReplyFlag(reply, body && component->enabled);
        }
        // ボディが無い、または無効なら、それ以外の値は読めない。
        if (!body || !component->enabled) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        return ReadBodyValue(reply, selector, *component, *body);
    }
    // 書き込みとコマンドは、固定更新中の有効なボディだけを対象にする。
    if (!fixedUpdate) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (!body || !component->enabled) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return ApplyBodyChange(target, request, *component, *body);
}

ManagedBridgeStatus ManagedPhysicsBridge::RunWorld(const physics::World& world,
    const ManagedBridgeRequest& request, ManagedBridgeReply& reply)
{
    if (request.op != ManagedBridgeOp::PHYSICS_WORLD_READ) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (request.flags || request.inputBytes) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    switch (static_cast<ManagedPhysicsWorldValue>(request.index)) {
    case ManagedPhysicsWorldValue::GRAVITY:
        return ReplyVector(reply, world.GetGravity());
    case ManagedPhysicsWorldValue::LAYERS_COLLIDE:
        if (!std::isfinite(request.x) || !std::isfinite(request.y) || request.x < 0 || request.x > 31
            || request.y < 0 || request.y > 31 || std::floor(request.x) != request.x || std::floor(request.y) != request.y) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return ReplyFlag(reply, world.LayersCollide(static_cast<int>(request.x), static_cast<int>(request.y)));
    default:
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
}

ManagedBridgeStatus ManagedPhysicsBridge::RunRotation(GameObject& target, bool writing, std::span<const float> values,
    ManagedServiceResult& result, bool fixedUpdate)
{
    RigidBodyComponent* component = target.GetComponent<RigidBodyComponent>();
    if (!component || !component->rigidBody || !component->enabled) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    physics::RigidBody& body = *component->rigidBody;
    if (!writing) {
        if (!values.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const math::Quaternion rotation = body.GetRotation();
        if (!IsFinite(rotation)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        result.values = {rotation.x, rotation.y, rotation.z, rotation.w};
        return ManagedBridgeStatus::OK;
    }
    if (!fixedUpdate) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    if (values.size() != 4) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Quaternion rotation{values[0], values[1], values[2], values[3]};
    if (!Normalizable(rotation)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    physics::RigidBody candidate = body;
    candidate.SetRotation(rotation);
    const math::Quaternion candidateRotation = candidate.GetRotation();
    if (!candidate.IsFiniteState() || !PrepareTeleport(target, candidate.GetPosition(), &candidateRotation)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Quaternion confirmedRotation = Shadow(target)->worldRotation;
    candidate.SetRotation(confirmedRotation);
    if (!candidate.IsFiniteState()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    body.SetRotation(confirmedRotation);
    CommitTransforms();
    component->ResetPhysicsSyncState(target.transform.worldPosition, body.GetRotation());
    return ManagedBridgeStatus::OK;
}

namespace {

/// @brief WheelCollider の設定を読み取るか、検証済みの寸法と支持力の設定をまとめて反映する。
/// @param[in,out] wheel 現在の車輪設定。書き込みに失敗した場合は変更しない。
/// @param[in] property 0 は有効状態、1 は寸法と内蔵サスペンションの一括設定。
/// @param[in] writing 設定を書き込む要求か。
/// @param[in] values 書き込み値。寸法の単位はメートル。
/// @param[out] result 読み出した有効状態。
/// @param[in] fixedUpdate Play の固定更新中か。
ManagedBridgeStatus WheelSettings(WheelColliderComponent& wheel, uint32_t property, bool writing,
    std::span<const float> values, ManagedServiceResult& result, bool fixedUpdate)
{
    constexpr uint32_t ENABLED = 0;
    constexpr uint32_t CONFIGURATION = 1;
    if (!writing) {
        if (property != ENABLED || !values.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        result.integer = wheel.enabled ? 1 : 0;
        return ManagedBridgeStatus::OK;
    }
    if (!fixedUpdate) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }

    const auto isFlag = [](float value) { return value == 0.0f || value == 1.0f; };
    if (property == ENABLED) {
        if (values.size() != 1 || !isFlag(values.front())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        wheel.enabled = values.front() != 0.0f;
        return ManagedBridgeStatus::OK;
    }
    if (property != CONFIGURATION || values.size() != 4 || !isFlag(values[3])) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }

    WheelColliderComponent updated = wheel;
    updated.radius = values[0];
    updated.width = values[1];
    updated.suspensionTravel = values[2];
    updated.simulateSuspension = values[3] != 0.0f;
    if (!updated.HasValidDimensions()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    wheel = updated;
    return ManagedBridgeStatus::OK;
}

} // namespace

namespace {
/// @brief Collider の形状の寸法を読み取る (property 3)。種類ごとに値の個数が違う。
ManagedBridgeStatus ReadColliderShape(GameObject& target, uint32_t kind, ManagedServiceResult& result)
{
    if (kind == 2 || kind == 16) {
        const auto size = kind == 2 ? target.GetComponent<BoxColliderComponent>()->size : target.GetComponent<AabbColliderComponent>()->size;
        result.values = {size.x, size.y, size.z};
    } else if (kind == 3) {
        result.values = {target.GetComponent<SphereColliderComponent>()->radius};
    } else if (kind == 4) {
        const auto& shape = *target.GetComponent<CapsuleColliderComponent>();
        result.values = {shape.radius, shape.halfHeight};
    } else if (kind == 15) {
        const auto& shape = *target.GetComponent<CylinderColliderComponent>();
        result.values = {shape.radius, shape.halfHeight};
    } else {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief MeshCollider か ConvexHullCollider のメッシュ設定を読み取る (property 13〜15)。
ManagedBridgeStatus ReadColliderMesh(GameObject& target, uint32_t kind, uint32_t property, ManagedServiceResult& result)
{
    if (kind != 17 && kind != 18) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const auto* mesh = kind == 17 ? target.GetComponent<MeshColliderComponent>() : nullptr;
    const auto* hull = kind == 18 ? target.GetComponent<ConvexHullColliderComponent>() : nullptr;
    if (property == 13) {
        result.text = {mesh ? mesh->meshPath : hull->meshPath};
    } else if (property == 14) {
        result.integer = mesh ? mesh->meshIndex : hull->meshIndex;
    } else {
        result.integer = (mesh ? mesh->useTransformScale : hull->useTransformScale) ? 1 : 0;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief property 0〜2・4〜12 の読み取り。扱わない property は UNSUPPORTED。
ManagedBridgeStatus ReadColliderBasic(GameObject& target, const ColliderComponent& component, uint32_t property, ManagedServiceResult& result)
{
    switch (property) {
    case 0:
        result.integer = component.enabled ? 1 : 0;
        break;
    case 1:
        result.integer = component.isTrigger ? 1 : 0;
        break;
    case 2:
        result.values = {component.center.x, component.center.y, component.center.z};
        break;
    case 4:
        result.values = {component.material.staticFriction};
        break;
    case 5:
        result.values = {component.material.dynamicFriction};
        break;
    case 6:
        result.values = {component.material.restitution};
        break;
    case 7:
        result.values = {component.material.density};
        break;
    case 8:
        result.text = {component.physicsMaterialPath};
        break;
    case 9:
        result.integer = component.attachToParentBody ? 1 : 0;
        break;
    case 10: {
        math::Vector3 min, max;
        result.integer = ScriptColliderProxy::TryGetPrimitiveWorldBounds(&target, min, max) ? 1 : 0;
        if (result.integer) {
            result.values = {min.x, min.y, min.z, max.x, max.y, max.z};
        }
        break;
    }
    case 11:
        result.integer = static_cast<int64_t>(component.material.restitutionCombine);
        break;
    case 12:
        result.integer = static_cast<int64_t>(component.material.frictionCombine);
        break;
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Collider の読み取り。値を持たない property の番号ごとに、基本・形状・メッシュの読み取りへ振り分ける。
ManagedBridgeStatus ReadCollider(const ManagedServiceCall& call, uint32_t kind, const ColliderComponent& component, ManagedServiceResult& result)
{
    if (!call.values.empty() || !call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const uint32_t property = call.request.index;
    if (property == 3) {
        return ReadColliderShape(call.target, kind, result);
    }
    if (property >= 13 && property <= 15) {
        return ReadColliderMesh(call.target, kind, property, result);
    }
    return ReadColliderBasic(call.target, component, property, result);
}
/// @brief 箱か AABB の寸法を、境界が有限であることを確かめてから設定する。
ManagedBridgeStatus WriteBoxSize(GameObject& target, uint32_t kind, ColliderComponent& component, std::span<const float> values)
{
    if (values.size() != 3 || values[0] <= 0 || values[1] <= 0 || values[2] <= 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Vector3 size{values[0], values[1], values[2]};
    if (!ShapeBoundsFinite(target, size * 0.5f) || !std::isfinite(size.x * size.y * size.z)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ReleaseInertiaSource(target, component.collider.get());
    if (kind == 2) {
        target.GetComponent<BoxColliderComponent>()->SetSize(size);
    } else {
        target.GetComponent<AabbColliderComponent>()->SetSize(size);
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 球の半径を、境界が有限であることを確かめてから設定する。
ManagedBridgeStatus WriteSphereRadius(GameObject& target, ColliderComponent& component, std::span<const float> values)
{
    if (values.size() != 1 || values[0] < 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const float radius = values[0];
    if (!ShapeBoundsFinite(target, {radius, radius, radius}) || !std::isfinite(radius * radius * radius)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ReleaseInertiaSource(target, component.collider.get());
    target.GetComponent<SphereColliderComponent>()->SetRadius(values[0]);
    return ManagedBridgeStatus::OK;
}
/// @brief カプセルか円柱の半径と半分の高さを、境界が有限であることを確かめてから設定する。
ManagedBridgeStatus WriteCapsuleSize(GameObject& target, uint32_t kind, ColliderComponent& component, std::span<const float> values)
{
    if (values.size() != 2 || values[0] < 0 || values[1] < 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!ShapeBoundsFinite(target, {values[0], values[0] + values[1], values[0]})
        || !std::isfinite(values[0] * values[0] * (values[0] + values[1]))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ReleaseInertiaSource(target, component.collider.get());
    if (kind == 4) {
        target.GetComponent<CapsuleColliderComponent>()->SetCapsule(values[0], values[1]);
    } else {
        target.GetComponent<CylinderColliderComponent>()->SetCylinder(values[0], values[1]);
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 形状の寸法 (property 3) の書き込み。種類ごとの設定へ振り分ける。
ManagedBridgeStatus WriteColliderShape(GameObject& target, uint32_t kind, ColliderComponent& component, std::span<const float> values)
{
    if (kind == 2 || kind == 16) {
        return WriteBoxSize(target, kind, component, values);
    }
    if (kind == 3) {
        return WriteSphereRadius(target, component, values);
    }
    if (kind == 4 || kind == 15) {
        return WriteCapsuleSize(target, kind, component, values);
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}
/// @brief 中心 (property 2) の書き込み。ワールドの位置が有限であることを確かめる。
ManagedBridgeStatus WriteColliderCenter(GameObject& target, ColliderComponent& component, std::span<const float> values)
{
    if (values.size() != 3) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const math::Vector3 center{values[0], values[1], values[2]};
    const math::Vector3& scale = target.transform.worldScale;
    const math::Vector3 scaledCenter{center.x * scale.x, center.y * scale.y, center.z * scale.z};
    if (!IsFinite(scaledCenter) || !IsFinite(target.transform.worldPosition + target.transform.worldRotation * scaledCenter)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    component.SetCenter({values[0], values[1], values[2]});
    return ManagedBridgeStatus::OK;
}
/// @brief 物理マテリアルの値 1 つ (property 4〜7、摩擦・反発・密度) を設定する。
ManagedBridgeStatus WriteMaterialValue(ColliderComponent& component, uint32_t property, float value)
{
    if (value < 0 || (property == 6 && value > 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto material = component.material;
    if (property == 4) {
        material.staticFriction = value;
    }
    if (property == 5) {
        material.dynamicFriction = value;
    }
    if (property == 6) {
        material.restitution = value;
    }
    if (property == 7) {
        material.density = value;
    }
    component.SetMaterial(material);
    return ManagedBridgeStatus::OK;
}
/// @brief 値が 1 つの property (0・1・9・11・12・15) の書き込み。それ以外は物理マテリアルの値として扱う。
ManagedBridgeStatus WriteColliderScalar(GameObject& target, uint32_t kind, ColliderComponent& component, uint32_t property, float value)
{
    if (property == 11 || property == 12) {
        if (value < 0 || value > 4 || std::floor(value) != value) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        auto material = component.material;
        const auto combine = static_cast<physics::PhysicsMaterialCombine>(static_cast<uint32_t>(value));
        (property == 11 ? material.restitutionCombine : material.frictionCombine) = combine;
        component.SetMaterial(material);
        return ManagedBridgeStatus::OK;
    }
    if (property == 15) {
        if ((kind != 17 && kind != 18) || (value != 0 && value != 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (kind == 17) {
            target.GetComponent<MeshColliderComponent>()->useTransformScale = value == 1;
        } else {
            target.GetComponent<ConvexHullColliderComponent>()->useTransformScale = value == 1;
        }
        return ManagedBridgeStatus::OK;
    }
    if (property == 0 || property == 1 || property == 9) {
        if (value != 0 && value != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (property == 0) {
            component.SetEnabled(value == 1);
        } else if (property == 1) {
            component.SetTrigger(value == 1);
        } else {
            component.attachToParentBody = value == 1;
        }
        return ManagedBridgeStatus::OK;
    }
    if (property < 4 || property > 7) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return WriteMaterialValue(component, property, value);
}
/// @brief Collider の書き込み。固定更新中だけ許し、値が有限であることを確かめてから反映する。
ManagedBridgeStatus WriteCollider(const ManagedServiceCall& call, uint32_t kind, ColliderComponent& component)
{
    if (!call.fixedUpdate) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    const auto values = call.values;
    for (float value : values) {
        if (!std::isfinite(value)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    const uint32_t property = call.request.index;
    if (property == 8) {
        if (!values.empty() || call.text.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        component.SetPhysicsMaterialPath(call.text[0]);
        return ManagedBridgeStatus::OK;
    }
    if (!call.text.empty()) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (property == 3) {
        return WriteColliderShape(call.target, kind, component, values);
    }
    if (property == 2) {
        return WriteColliderCenter(call.target, component, values);
    }
    if (values.size() != 1) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return WriteColliderScalar(call.target, kind, component, property, values[0]);
}
} // namespace
/// @brief Collider の読み書きを、種類から対象の Component を選んで処理する。WheelCollider は専用の設定として扱う。
ManagedBridgeStatus ManagedPhysicsBridge::RunCollider(const ManagedServiceCall& call, uint32_t kind, bool writing, ManagedServiceResult& result)
{
    GameObject& target = call.target;
    if (!target.IsValid() || !target.GetScene()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (kind == static_cast<uint32_t>(ManagedNativeComponentKind::WHEEL_COLLIDER)) {
        auto* wheel = target.GetComponent<WheelColliderComponent>();
        if (!wheel) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        if (!call.text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        return WheelSettings(*wheel, call.request.index, writing, call.values, result, call.fixedUpdate);
    }
    ColliderComponent* component = SelectCollider(target, kind);
    if (!component) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    return writing ? WriteCollider(call, kind, *component) : ReadCollider(call, kind, *component, result);
}
/// @brief Collider への命令 (物理マテリアルのプリセット・メッシュの設定) を、固定更新中だけ処理する。
ManagedBridgeStatus ManagedPhysicsBridge::RunColliderCommand(const ManagedServiceCall& call, uint32_t kind, ManagedServiceResult& result)
{
    if (!call.fixedUpdate) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    GameObject& target = call.target;
    const auto& text = call.text;
    const uint32_t command = call.request.index;
    ColliderComponent* component = SelectCollider(target, kind);
    if (!component) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (command == 0) {
        if (!call.values.empty() || text.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto* material = physics::PhysicsMaterial::FindPreset(text[0].c_str());
        result.integer = material ? 1 : 0;
        if (material) {
            component->SetMaterial(*material);
        }
        return ManagedBridgeStatus::OK;
    }
    if (command != 1) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if ((kind != 17 && kind != 18) || !call.values.empty() || text.size() != 2) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    int index = 0;
    const auto parsed = std::from_chars(text[1].data(), text[1].data() + text[1].size(), index);
    if (parsed.ec != std::errc{} || parsed.ptr != text[1].data() + text[1].size() || index < 0) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    ReleaseInertiaSource(target, component->collider.get());
    if (kind == 17) {
        target.GetComponent<MeshColliderComponent>()->SetMesh(text[0], index);
    } else {
        target.GetComponent<ConvexHullColliderComponent>()->SetMesh(text[0], index);
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus ManagedPhysicsBridge::MoveWorld(GameObject& target, const math::Vector3& position, bool fixedUpdate)
{
    if (!IsFinite(position)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (auto* component = target.GetComponent<RigidBodyComponent>(); component && component->enabled && component->rigidBody) {
        ManagedBridgeRequest request{};
        ManagedBridgeReply reply{};
        request.op = ManagedBridgeOp::PHYSICS_BODY_COMMAND;
        request.index = static_cast<uint32_t>(ManagedPhysicsBodyCommand::TELEPORT);
        request.x = position.x;
        request.y = position.y;
        request.z = position.z;
        return RunBody(target, request, reply, fixedUpdate);
    }
    if (!PrepareTeleport(target, position)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CommitTransforms();
    return ManagedBridgeStatus::OK;
}

namespace {
/// @brief 問い合わせの種類と入力の読み取り結果。
struct QuerySpec {
    bool filtered = false;                              ///< フィルター付きか。
    bool ray = false;                                   ///< 最初のヒットだけを返すレイか。
    bool all = false;                                   ///< すべてのヒットを返すレイか。
    bool sphere = false;                                ///< 球のキャストか。
    bool overlap = false;                               ///< 球の重なりか。
    math::Vector3 direction = math::Vector3::ZERO;      ///< レイの方向。
    float radius = 0.0f;                                ///< 球の半径。
    uint32_t mask = UINT32_MAX;                         ///< 対象のレイヤーマスク。
    uint32_t triggers = 0;                              ///< トリガーの扱い (0 全て・1 除外・2 のみ)。
};
/// @brief 要求の op から問い合わせの種類を判別する。どの種類でもなければ false。
bool ClassifyQuery(ManagedBridgeOp op, QuerySpec& spec)
{
    spec.filtered = op >= ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED && op <= ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED;
    spec.ray = op == ManagedBridgeOp::PHYSICS_RAYCAST || op == ManagedBridgeOp::PHYSICS_RAYCAST_FILTERED;
    spec.all = op == ManagedBridgeOp::PHYSICS_RAYCAST_ALL || op == ManagedBridgeOp::PHYSICS_RAYCAST_ALL_FILTERED;
    spec.sphere = op == ManagedBridgeOp::PHYSICS_SPHERE_CAST || op == ManagedBridgeOp::PHYSICS_SPHERE_CAST_FILTERED;
    spec.overlap = op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE || op == ManagedBridgeOp::PHYSICS_OVERLAP_SPHERE_FILTERED;
    return spec.ray || spec.all || spec.sphere || spec.overlap;
}
/// @brief 種類ごとの基本の入力の大きさを返す。フィルター付きなら別に 16 バイトが続く。
uint32_t QueryBaseBytes(const QuerySpec& spec)
{
    if (spec.overlap) {
        return 0u;
    }
    return spec.sphere ? 16u : 12u;
}
/// @brief 方向と半径を読み取り、有限であることを確かめる。
bool ReadQueryShape(const ManagedBridgeRequest& request, QuerySpec& spec)
{
    spec.direction = spec.overlap ? math::Vector3::ZERO : InputVector(request);
    spec.radius = spec.overlap ? request.w : 0.0f;
    if (spec.sphere) {
        std::memcpy(&spec.radius, request.input + 12, sizeof(spec.radius));
    }
    return IsFinite(spec.direction) && std::isfinite(spec.direction.LengthSq()) && std::isfinite(spec.radius) && spec.radius >= 0;
}
/// @brief 要求から問い合わせの種類を判別し、入力の大きさ・有限性・フィルターを読み取る。
ManagedBridgeStatus ParseQuery(const ManagedBridgeRequest& request, QuerySpec& spec)
{
    if (!ClassifyQuery(request.op, spec)) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const uint32_t baseBytes = QueryBaseBytes(spec);
    const uint32_t inputBytes = baseBytes + (spec.filtered ? 16u : 0u);
    if (request.flags || request.index || request.inputBytes != inputBytes || (inputBytes && !request.input)
        || !IsFinite(Vector(request)) || !std::isfinite(request.w) || request.w < 0 || !ReadQueryShape(request, spec)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // フィルター付きなら、レイヤーマスクとトリガーの扱いを読む。
    if (spec.filtered) {
        std::memcpy(&spec.mask, request.input + baseBytes, 4);
        std::memcpy(&spec.triggers, request.input + baseBytes + 4, 4);
        if (spec.triggers > 2) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 問い合わせの種類に対応する計測のマーカー名を返す。基準計測の名前に揃える。
const char* QueryMarkerName(const QuerySpec& spec)
{
    if (spec.overlap) {
        return "ManagedPhysicsBridge::Query.OverlapSphere";
    }
    if (spec.all) {
        return "ManagedPhysicsBridge::Query.RaycastAll";
    }
    return spec.sphere ? "ManagedPhysicsBridge::Query.SphereCast" : "ManagedPhysicsBridge::Query.Raycast";
}
/// @brief Collider から所有するオブジェクトを引く。World の非所有ポインターは、現 Scene の所有 pointer と一致するまで参照先を読まない。
/// @note 車輪のレイは候補が数個だけの照会を 1 フレームに数百回行う。全件の表が要るまでは、メモリーを確保せずに答える。
class QueryOwnerResolver {
public:
    /// @param[in] scene 照会の対象のシーン。
    /// @param[in,out] hints 前の照会が残した手がかり。見つけた所有者で上書きする。
    /// @param[in] complete 全件を最初に収集するなら true。そうでなければ少数だけ直接探す。
    QueryOwnerResolver(Scene& scene, ColliderOwnerHints& hints, bool complete) : m_scene(scene), m_hints(hints)
    {
        if (complete) {
            CollectQueryColliderOwners(m_scene, m_allOwners.emplace());
        }
    }
    /// @brief Collider の所有者を返す。見つからなければ nullptr。
    GameObject* Resolve(const physics::Collider* source)
    {
        if (!source) {
            return nullptr;
        }
        if (m_allOwners) {
            return FindInAllOwners(source);
        }

        // 前の照会で見つけた個体が、今もその形状を持っているなら答えは決まる。形状を所有するコンポーネントは 1 つしかない。
        ColliderOwnerHint& hint = m_hints[std::hash<const physics::Collider*>{}(source) % m_hints.size()];
        if (hint.source == source) {
            if (GameObject* owner = hint.verify(m_scene, hint.entity, source)) {
                return owner;
            }
        }

        // この照会ですでに探した形状は、所有者がいなかった場合も探し直さない。
        for (size_t index = 0; index < m_searchedCount; ++index) {
            if (m_searched[index].source == source) {
                return m_searched[index].owner;
            }
        }

        // 計測するのは探しに行くときだけ。手がかりで済む照会は、確認そのものより計測の方が重い。
        const profiler::ProfileScope ownerResolveScope(profiler::ProfilerMarker{"ManagedPhysicsBridge::Query.OwnerResolve", "PhysicsQuery"});
        // 直接探す数が増えすぎる照会は、全件の表を作った方が速い。
        if (m_searchedCount == m_searched.size()) {
            CollectQueryColliderOwners(m_scene, m_allOwners.emplace());
            return FindInAllOwners(source);
        }
        GameObject* owner = FindQueryColliderOwner(m_scene, source, hint);
        m_searched[m_searchedCount++] = {source, owner};
        return owner;
    }

private:
    /// @brief 直接探した形状と、その答え。
    struct SearchedOwner {
        const physics::Collider* source; ///< 探した形状のアドレス。
        GameObject* owner;               ///< 見つけた所有者。いなければ nullptr。
    };

    GameObject* FindInAllOwners(const physics::Collider* source) const
    {
        const auto found = m_allOwners->find(source);
        return found == m_allOwners->end() ? nullptr : found->second;
    }

    static constexpr size_t DIRECT_SEARCH_LIMIT = 7;            ///< 直接探す形状の数の上限。これを超えたら全件を収集する。
    Scene& m_scene;                                             ///< 照会の対象のシーン。
    ColliderOwnerHints& m_hints;                                ///< 照会をまたいで残る手がかり。
    std::array<SearchedOwner, DIRECT_SEARCH_LIMIT> m_searched{}; ///< この照会で直接探した形状。
    size_t m_searchedCount = 0;                                 ///< m_searched の使用数。
    std::optional<ColliderOwners> m_allOwners;                  ///< Collider から所有者への全件の表。要るときだけ作る。
};
/// @brief レイヤーマスク・トリガーの扱い・除外対象を満たす Collider かを返す。
bool PassesQueryFilter(QueryOwnerResolver& resolver, const QuerySpec& spec, const GameObject* ignored, const physics::ColliderInstance& instance)
{
    GameObject* owner = resolver.Resolve(instance.collider);
    return owner && owner != ignored && owner->layer >= 0 && owner->layer < 32
        && ((spec.mask >> static_cast<uint32_t>(owner->layer)) & 1u) != 0
        && (spec.triggers == 0 || (spec.triggers == 1 ? !instance.isTrigger : instance.isTrigger));
}
/// @brief レイのヒットを、所有者と有限性を確かめて結果へ追加する。
bool AppendQueryHit(QueryOwnerResolver& resolver, const physics::RaycastHit& hit, std::vector<ManagedPhysicsHit>& result)
{
    GameObject* owner = resolver.Resolve(hit.collider);
    if (!owner || !IsFinite(hit.point) || !IsFinite(hit.normal) || !std::isfinite(hit.distance) || hit.distance < 0) {
        return false;
    }
    result.push_back({owner, hit.point, hit.normal, hit.distance});
    return true;
}
/// @brief 球の重なりを調べ、GameObject ごとに 1 件を結果へ追加する。
template <class Filter>
void RunOverlapQuery(const physics::World& world, const ManagedBridgeRequest& request, const QuerySpec& spec, QueryOwnerResolver& resolver,
    const Filter& filter, std::vector<ManagedPhysicsHit>& result)
{
    std::vector<const physics::ColliderInstance*> worldHits;
    {
        const profiler::ProfileScope worldScope(profiler::ProfilerMarker{"ManagedPhysicsBridge::Query.World", "PhysicsQuery"});
        worldHits = world.Query().OverlapSphere(Vector(request), spec.radius, filter);
    }
    std::unordered_set<GameObject*> seen;
    for (const physics::ColliderInstance* hit : worldHits) {
        GameObject* owner = resolver.Resolve(hit->collider);
        if (owner && seen.insert(owner).second) {
            result.push_back({owner});
        }
    }
}
/// @brief レイが貫くすべてのヒットを結果へ追加する。不正なヒットがあれば INVALID_ARGUMENT。
template <class Filter>
ManagedBridgeStatus RunRaycastAllQuery(const physics::World& world, const ManagedBridgeRequest& request, const QuerySpec& spec,
    QueryOwnerResolver& resolver, const Filter& filter, std::vector<ManagedPhysicsHit>& result)
{
    std::vector<physics::RaycastHit> worldHits;
    {
        const profiler::ProfileScope worldScope(profiler::ProfilerMarker{"ManagedPhysicsBridge::Query.World", "PhysicsQuery"});
        worldHits = world.Query().RaycastAll(Vector(request), spec.direction, request.w, filter);
    }
    for (const physics::RaycastHit& hit : worldHits) {
        if (!AppendQueryHit(resolver, hit, result)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 最初のヒット 1 件 (レイか球のキャスト) を結果へ追加する。不正なヒットなら INVALID_ARGUMENT。
template <class Filter>
ManagedBridgeStatus RunSingleCastQuery(const physics::World& world, const ManagedBridgeRequest& request, const QuerySpec& spec,
    QueryOwnerResolver& resolver, const Filter& filter, std::vector<ManagedPhysicsHit>& result)
{
    physics::RaycastHit hit;
    bool found = false;
    {
        const profiler::ProfileScope worldScope(profiler::ProfilerMarker{"ManagedPhysicsBridge::Query.World", "PhysicsQuery"});
        found = spec.sphere ? world.Query().SphereCast(Vector(request), spec.radius, spec.direction, request.w, hit, filter)
                            : world.Query().Raycast(Vector(request), spec.direction, request.w, hit, filter);
    }
    if (found && !AppendQueryHit(resolver, hit, result)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}
} // namespace
/// @brief レイ・球のキャスト・重なりを調べ、Scene に属する所有者つきのヒットを返す。成功時だけ hits を置き換える。
ManagedBridgeStatus ManagedPhysicsBridge::Query(Scene& scene, const physics::World& world,
    const ManagedBridgeRequest& request, std::vector<ManagedPhysicsHit>& hits, GameObject* ignored)
{
    QuerySpec spec;
    const ManagedBridgeStatus parsed = ParseQuery(request, spec);
    if (parsed != ManagedBridgeStatus::OK) {
        return parsed;
    }
    // 所有者の結果は、この読み取り専用照会の間だけ有効。削除、Play/Stop、シーンの置換を越えて生ポインターを保持しない。
    // マーカー名とカテゴリは基準計測に揃える。有効な照会スコープ数は実際の呼び出し回数を示す。
    const profiler::ProfileScope queryScope(profiler::ProfilerMarker{QueryMarkerName(spec), "PhysicsQuery"});
    QueryOwnerResolver resolver(scene, m_ownerHints, spec.all || spec.overlap);
    const auto filter = [&](const physics::ColliderInstance& instance) { return PassesQueryFilter(resolver, spec, ignored, instance); };
    ManagedBridgeStatus status = ManagedBridgeStatus::OK;
    if (spec.overlap) {
        RunOverlapQuery(world, request, spec, resolver, filter, m_queryHits);
    } else if (spec.all) {
        status = RunRaycastAllQuery(world, request, spec, resolver, filter, m_queryHits);
    } else {
        status = RunSingleCastQuery(world, request, spec, resolver, filter, m_queryHits);
    }
    if (status == ManagedBridgeStatus::OK) {
        hits.swap(m_queryHits);
    }
    // 途中までの結果も、呼び出し側から受け取った古い結果も残さない。次の照会は空から始まる。
    m_queryHits.clear();
    return status;
}
}
