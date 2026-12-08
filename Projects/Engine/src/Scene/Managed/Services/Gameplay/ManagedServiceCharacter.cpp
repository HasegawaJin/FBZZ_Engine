/// @file    ManagedServiceCharacter.cpp
/// @brief   キャラクター操作の位相制約と書き換え前のコピー検証。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceSelectors.hpp"

#include <Engine/Scene/Components/Physics/CharacterControllerComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <cmath>
#include <iterator>

namespace fbzz::scene::managed_detail {

ManagedBridgeStatus RunManagedCharacterService(GameObject& target, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    ManagedServiceResult& output, bool fixedUpdate, bool collisionCallback)
{
    auto* controller = target.GetComponent<CharacterControllerComponent>();
    if (!controller) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // 読み取りか・実行条件は契約の属性表で決める。数値引数の個数は selector の番号順に並べた表で引く。
    constexpr size_t valueCounts[] = {1, 3, 1, 3, 3, 6, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 3};
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || request.index >= std::size(valueCounts)) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const auto selector = static_cast<CharacterControllerSelector>(request.index);
    const bool readOnly = info->access == ManagedSelectorAccess::READ;
    const auto& values = arguments.values;
    const bool integerIsFlag = selector == CharacterControllerSelector::SET_ENABLED;
    if (request.flags != (readOnly ? 1u : 0u) || values.size() != valueCounts[request.index] || !arguments.text.empty()
        || arguments.relatedId || (integerIsFlag ? arguments.integer != 0 && arguments.integer != 1 : arguments.integer != 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info->scope, fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 接地の登録だけは、固定更新に加えて物理の接触通知の中でも受け付ける。表では Play 中だけと宣言し、残りの条件をここで見る。
    if (selector == CharacterControllerSelector::REGISTER_GROUND_CONTACT && !fixedUpdate && !collisionCallback) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    auto* component = target.GetComponent<RigidBodyComponent>();
    physics::RigidBody* body = component && component->enabled ? component->rigidBody.get() : nullptr;
    if (readOnly) {
        switch (selector) {
        case CharacterControllerSelector::GET_VELOCITY:
        case CharacterControllerSelector::GET_HORIZONTAL_VELOCITY:
        case CharacterControllerSelector::GET_GROUND_NORMAL: {
            math::Vector3 vector = controller->groundNormal;
            if (selector == CharacterControllerSelector::GET_VELOCITY) {
                vector = controller->GetVelocity(body);
            } else if (selector == CharacterControllerSelector::GET_HORIZONTAL_VELOCITY) {
                vector = controller->GetHorizontalVelocity(body);
            }
            output.values = {vector.x, vector.y, vector.z};
            break;
        }
        case CharacterControllerSelector::IS_GROUNDED:
            output.integer = controller->isGrounded ? 1 : 0;
            break;
        case CharacterControllerSelector::GET_VERTICAL_SPEED:
            output.values = {controller->verticalSpeed};
            break;
        default:
            output.integer = controller->enabled ? 1 : 0;
            break;
        }
        return ManagedBridgeStatus::OK;
    }
    // 速度や位置を直接変える selector (TICK〜MOVE) は、有効な RigidBody を必要とする。
    if (request.index <= SelectorNumber(CharacterControllerSelector::MOVE) && !body) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (!controller->IsFiniteState() || (body && !body->IsFiniteState())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CharacterControllerComponent candidate = *controller;
    physics::RigidBody bodyCandidate = body ? *body : physics::RigidBody{};
    physics::RigidBody* bodyView = body ? &bodyCandidate : nullptr;
    math::Vector3 normal = math::Vector3::ZERO;
    switch (selector) {
    case CharacterControllerSelector::TICK:
        if (values[0] < 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.Tick(bodyView, values[0]);
        break;
    case CharacterControllerSelector::JUMP:
        candidate.Jump(bodyView, {values[0], values[1], values[2]});
        break;
    case CharacterControllerSelector::JUMP_AT_VELOCITY:
        if (!std::isfinite((values[0] - bodyCandidate.GetVelocity().y) * bodyCandidate.GetMass())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.JumpAtVelocity(bodyView, values[0]);
        break;
    case CharacterControllerSelector::SET_HORIZONTAL_VELOCITY:
        candidate.SetHorizontalVelocity(bodyView, {values[0], values[1], values[2]});
        break;
    case CharacterControllerSelector::ADD_HORIZONTAL_VELOCITY:
        candidate.AddHorizontalVelocity(bodyView, {values[0], values[1], values[2]});
        break;
    case CharacterControllerSelector::MOVE: {
        // values は [目標速度 xyz, 経過秒, 加速度, 減速度]。負の加速度・減速度は既定値を使う指定。
        const math::Vector3 desiredVelocity{values[0], values[1], values[2]};
        const float deltaSeconds = values[3];
        const float acceleration = values[4];
        const float deceleration = values[5];
        if (deltaSeconds < 0 || !std::isfinite(desiredVelocity.LengthSq())
            || (acceleration >= 0 && !std::isfinite(acceleration * deltaSeconds))
            || (deceleration >= 0 && !std::isfinite(deceleration * deltaSeconds))) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.Move(bodyView, desiredVelocity, deltaSeconds, acceleration, deceleration);
        break;
    }
    case CharacterControllerSelector::FORCE_GROUNDED:
        normal = {values[0], values[1], values[2]};
        if (!std::isfinite(normal.LengthSq())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.ForceGrounded(normal);
        break;
    case CharacterControllerSelector::FORCE_AIRBORNE:
        candidate.ForceAirborne();
        break;
    case CharacterControllerSelector::USE_AUTOMATIC_GROUNDING:
        candidate.UseAutomaticGrounding();
        break;
    case CharacterControllerSelector::SET_ENABLED:
        candidate.enabled = arguments.integer == 1;
        break;
    case CharacterControllerSelector::REGISTER_GROUND_CONTACT: {
        normal = {values[0], values[1], values[2]};
        if (!std::isfinite(normal.LengthSq())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        CollisionInfo contact;
        contact.contactNormal = normal;
        candidate.RegisterGroundContact(contact);
        // RegisterGroundContact は実 body を GameObject から引くため、コピー検証では最大の速度射影を先に検証する。
        if (body && normal.LengthSq() > math::EPSILON) {
            const math::Vector3 unit = normal.Normalized();
            const float dot = math::Vector3::Dot(bodyCandidate.GetVelocity(), unit);
            if (!std::isfinite(dot) || !math::IsFinite(bodyCandidate.GetVelocity() - unit * dot)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
        }
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    if (!candidate.IsFiniteState() || (body && !bodyCandidate.IsFiniteState())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (selector == CharacterControllerSelector::REGISTER_GROUND_CONTACT) {
        CollisionInfo contact;
        contact.self = &target;
        contact.contactNormal = normal;
        controller->RegisterGroundContact(contact);
    } else {
        *controller = candidate;
        if (body) {
            *body = bodyCandidate;
        }
    }
    return ManagedBridgeStatus::OK;
}

}
