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

namespace {

/// 数値引数の個数。selector の番号順に並べた表で引く。
constexpr size_t kCharacterValueCounts[] = {1, 3, 1, 3, 3, 6, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 3};

/// 書き換え前のコピー検証に使う、コントローラーと RigidBody の複製。body が無いときは bodyView が nullptr になる。
struct CharacterDraft {
    CharacterControllerComponent candidate;
    physics::RigidBody bodyCandidate;
    physics::RigidBody* bodyView;
    math::Vector3 normal = math::Vector3::ZERO;

    CharacterDraft(const CharacterControllerComponent& controller, const physics::RigidBody* body)
        : candidate(controller)
        , bodyCandidate(body ? *body : physics::RigidBody{})
        , bodyView(body ? &bodyCandidate : nullptr)
    {
    }
    CharacterDraft(const CharacterDraft&) = delete;
    CharacterDraft& operator=(const CharacterDraft&) = delete;
};

/// 引数の形と実行条件 (位相) を確かめる。読み取りかは契約の属性表で決め、問題なければ OK を返す。
ManagedBridgeStatus CheckCharacterRequest(const ManagedSelectorInfo& info, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, bool fixedUpdate, bool collisionCallback)
{
    const auto selector = static_cast<CharacterControllerSelector>(request.index);
    const bool readOnly = info.access == ManagedSelectorAccess::READ;
    const bool integerIsFlag = selector == CharacterControllerSelector::SET_ENABLED;
    if (request.flags != (readOnly ? 1u : 0u) || arguments.values.size() != kCharacterValueCounts[request.index]
        || !arguments.text.empty() || arguments.relatedId
        || (integerIsFlag ? arguments.integer != 0 && arguments.integer != 1 : arguments.integer != 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (!IsManagedSelectorScopeAllowed(info.scope, fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 接地の登録だけは、固定更新に加えて物理の接触通知の中でも受け付ける。表では Play 中だけと宣言し、残りの条件をここで見る。
    if (selector == CharacterControllerSelector::REGISTER_GROUND_CONTACT && !fixedUpdate && !collisionCallback) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    return ManagedBridgeStatus::OK;
}

/// 読み取り selector の値を output へ書く。
void ReadCharacterState(CharacterControllerSelector selector, CharacterControllerComponent& controller, physics::RigidBody* body,
    ManagedServiceResult& output)
{
    switch (selector) {
    case CharacterControllerSelector::GET_VELOCITY:
    case CharacterControllerSelector::GET_HORIZONTAL_VELOCITY:
    case CharacterControllerSelector::GET_GROUND_NORMAL: {
        math::Vector3 vector = controller.groundNormal;
        if (selector == CharacterControllerSelector::GET_VELOCITY) {
            vector = controller.GetVelocity(body);
        } else if (selector == CharacterControllerSelector::GET_HORIZONTAL_VELOCITY) {
            vector = controller.GetHorizontalVelocity(body);
        }
        output.values = {vector.x, vector.y, vector.z};
        break;
    }
    case CharacterControllerSelector::IS_GROUNDED:
        output.integer = controller.isGrounded ? 1 : 0;
        break;
    case CharacterControllerSelector::GET_VERTICAL_SPEED:
        output.values = {controller.verticalSpeed};
        break;
    default:
        output.integer = controller.enabled ? 1 : 0;
        break;
    }
}

/// MOVE をコピーへ適用する。values は [目標速度 xyz, 経過秒, 加速度, 減速度]。負の加速度・減速度は既定値を使う指定。
ManagedBridgeStatus ApplyCharacterMove(CharacterDraft& draft, const std::vector<float>& values)
{
    const math::Vector3 desiredVelocity{values[0], values[1], values[2]};
    const float deltaSeconds = values[3];
    const float acceleration = values[4];
    const float deceleration = values[5];
    if (deltaSeconds < 0 || !std::isfinite(desiredVelocity.LengthSq())
        || (acceleration >= 0 && !std::isfinite(acceleration * deltaSeconds))
        || (deceleration >= 0 && !std::isfinite(deceleration * deltaSeconds))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    draft.candidate.Move(draft.bodyView, desiredVelocity, deltaSeconds, acceleration, deceleration);
    return ManagedBridgeStatus::OK;
}

/// REGISTER_GROUND_CONTACT をコピーへ適用する。実 body への速度射影はここで先に有限性を確かめる。
ManagedBridgeStatus ApplyCharacterGroundContact(CharacterDraft& draft, const std::vector<float>& values)
{
    draft.normal = {values[0], values[1], values[2]};
    if (!std::isfinite(draft.normal.LengthSq())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CollisionInfo contact;
    contact.contactNormal = draft.normal;
    draft.candidate.RegisterGroundContact(contact);
    // RegisterGroundContact は実 body を GameObject から引くため、コピー検証では最大の速度射影を先に検証する。
    if (draft.bodyView && draft.normal.LengthSq() > math::EPSILON) {
        const math::Vector3 unit = draft.normal.Normalized();
        const float dot = math::Vector3::Dot(draft.bodyCandidate.GetVelocity(), unit);
        if (!std::isfinite(dot) || !math::IsFinite(draft.bodyCandidate.GetVelocity() - unit * dot)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    return ManagedBridgeStatus::OK;
}

/// FORCE_GROUNDED をコピーへ適用する。
ManagedBridgeStatus ApplyCharacterForceGrounded(CharacterDraft& draft, const std::vector<float>& values)
{
    draft.normal = {values[0], values[1], values[2]};
    if (!std::isfinite(draft.normal.LengthSq())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    draft.candidate.ForceGrounded(draft.normal);
    return ManagedBridgeStatus::OK;
}

/// 書き込み selector をコピーへ適用する。検証に失敗すれば INVALID_ARGUMENT、未知の selector は UNSUPPORTED。
ManagedBridgeStatus ApplyCharacterWrite(CharacterControllerSelector selector, const ManagedServiceArguments& arguments, CharacterDraft& draft)
{
    const auto& values = arguments.values;
    switch (selector) {
    case CharacterControllerSelector::TICK:
        if (values[0] < 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        draft.candidate.Tick(draft.bodyView, values[0]);
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::JUMP:
        draft.candidate.Jump(draft.bodyView, {values[0], values[1], values[2]});
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::JUMP_AT_VELOCITY:
        if (!std::isfinite((values[0] - draft.bodyCandidate.GetVelocity().y) * draft.bodyCandidate.GetMass())) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        draft.candidate.JumpAtVelocity(draft.bodyView, values[0]);
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::SET_HORIZONTAL_VELOCITY:
        draft.candidate.SetHorizontalVelocity(draft.bodyView, {values[0], values[1], values[2]});
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::ADD_HORIZONTAL_VELOCITY:
        draft.candidate.AddHorizontalVelocity(draft.bodyView, {values[0], values[1], values[2]});
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::MOVE:
        return ApplyCharacterMove(draft, values);
    case CharacterControllerSelector::FORCE_GROUNDED:
        return ApplyCharacterForceGrounded(draft, values);
    case CharacterControllerSelector::FORCE_AIRBORNE:
        draft.candidate.ForceAirborne();
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::USE_AUTOMATIC_GROUNDING:
        draft.candidate.UseAutomaticGrounding();
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::SET_ENABLED:
        draft.candidate.enabled = arguments.integer == 1;
        return ManagedBridgeStatus::OK;
    case CharacterControllerSelector::REGISTER_GROUND_CONTACT:
        return ApplyCharacterGroundContact(draft, values);
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
}

/// 検証済みのコピーを実体へ反映する。接地の登録だけは実体側の登録関数を呼び直す。
void CommitCharacterDraft(CharacterControllerSelector selector, GameObject& target, CharacterControllerComponent& controller,
    physics::RigidBody* body, const CharacterDraft& draft)
{
    if (selector == CharacterControllerSelector::REGISTER_GROUND_CONTACT) {
        CollisionInfo contact;
        contact.self = &target;
        contact.contactNormal = draft.normal;
        controller.RegisterGroundContact(contact);
        return;
    }
    controller = draft.candidate;
    if (body) {
        *body = draft.bodyCandidate;
    }
}

}

ManagedBridgeStatus RunManagedCharacterService(GameObject& target, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    ManagedServiceResult& output, bool fixedUpdate, bool collisionCallback)
{
    auto* controller = target.GetComponent<CharacterControllerComponent>();
    if (!controller) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // 読み取りか・実行条件は契約の属性表で決める。数値引数の個数は selector の番号順に並べた表で引く。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    if (!info || request.index >= std::size(kCharacterValueCounts)) {
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    const ManagedBridgeStatus requestStatus = CheckCharacterRequest(*info, request, arguments, fixedUpdate, collisionCallback);
    if (requestStatus != ManagedBridgeStatus::OK) {
        return requestStatus;
    }
    const auto selector = static_cast<CharacterControllerSelector>(request.index);
    auto* component = target.GetComponent<RigidBodyComponent>();
    physics::RigidBody* body = component && component->enabled ? component->rigidBody.get() : nullptr;
    if (info->access == ManagedSelectorAccess::READ) {
        ReadCharacterState(selector, *controller, body, output);
        return ManagedBridgeStatus::OK;
    }
    // 速度や位置を直接変える selector (TICK〜MOVE) は、有効な RigidBody を必要とする。
    if (request.index <= SelectorNumber(CharacterControllerSelector::MOVE) && !body) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    if (!controller->IsFiniteState() || (body && !body->IsFiniteState())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CharacterDraft draft(*controller, body);
    const ManagedBridgeStatus applyStatus = ApplyCharacterWrite(selector, arguments, draft);
    if (applyStatus != ManagedBridgeStatus::OK) {
        return applyStatus;
    }
    if (!draft.candidate.IsFiniteState() || (body && !draft.bodyCandidate.IsFiniteState())) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    CommitCharacterDraft(selector, target, *controller, body, draft);
    return ManagedBridgeStatus::OK;
}

}
