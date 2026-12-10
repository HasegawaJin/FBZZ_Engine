/// @file    ManagedJointService.cpp
/// @brief   Joint の入力を全検証し、既存 row と World 宣言を一度だけ変更する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedJointService.hpp"
#include "../ManagedServiceCall.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../ManagedServicesBridge.hpp"
#include "../../Objects/ManagedObjectControls.hpp"
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Physics/ScriptJointProxy.hpp>
#include <Engine/Scene/Components/Physics/JointComponent.hpp>
#include <Engine/Scene/Components/Physics/RigidBodyComponent.hpp>
#include <cmath>
#include <unordered_set>
namespace fbzz::scene::managed_detail {
namespace {
/// @brief 対象が現在の Scene に属する、削除予約されていない RigidBody を持つか返す。
/// @param[in] scene 現在の Scene。
/// @param[in] object 調べるオブジェクト。
/// @return 接続できる剛体なら true。
bool Body(Scene& scene, GameObject& object)
{
    return object.IsValid() && object.GetScene() == &scene && scene.GetGameObject(object.GetID()) == &object
        && object.GetComponent<RigidBodyComponent>() && !ManagedObjectControls::IsPendingComponentRemoval(object, 1);
}
void Distance(JointComponent& row, float value)
{
    row.autoDistance = value <= 0;
    row.distance = row.autoDistance ? 0 : value;
}

/// @brief 鎖の転送 (BEGIN_CHAIN〜COMMIT_CHAIN) の selector かどうかを返す。これらは ManagedJointTransfers が扱う。
/// @param[in] selector Joint の selector。
/// @return 鎖の転送なら true。
bool IsChainTransfer(JointSelector selector)
{
    return selector == JointSelector::BEGIN_CHAIN || selector == JointSelector::SEND_CHAIN_CHUNK
        || selector == JointSelector::CANCEL_CHAIN || selector == JointSelector::COMMIT_CHAIN;
}

/// @brief 相手の GameObject を与えて接続する selector (CONNECT_FIXED〜CONNECT_SLIDER) かどうかを返す。
/// @param[in] selector Joint の selector。
/// @return 接続の selector なら true。
bool IsConnectSelector(JointSelector selector)
{
    switch (selector) {
    case JointSelector::CONNECT_FIXED:
    case JointSelector::CONNECT_DISTANCE:
    case JointSelector::CONNECT_ROPE:
    case JointSelector::CONNECT_SPRING:
    case JointSelector::CONNECT_HINGE:
    case JointSelector::CONNECT_SLIDER:
        return true;
    default:
        return false;
    }
}

/// @brief 接続の selector が作る Joint の種類を返す。
/// @param[in] selector 接続の selector。
/// @return Joint の種類。
JointType JointTypeFor(JointSelector selector)
{
    switch (selector) {
    case JointSelector::CONNECT_DISTANCE:
        return JointType::Distance;
    case JointSelector::CONNECT_ROPE:
        return JointType::Rope;
    case JointSelector::CONNECT_SPRING:
        return JointType::Spring;
    case JointSelector::CONNECT_HINGE:
        return JointType::Hinge;
    case JointSelector::CONNECT_SLIDER:
        return JointType::Slider;
    default:
        return JointType::Fixed;
    }
}

/// @brief selector が受け取る数値引数の個数を返す。
/// @param[in] selector Joint の selector。
/// @return 数値引数の個数。
uint32_t JointValueCount(JointSelector selector)
{
    switch (selector) {
    case JointSelector::SET_ENABLED:
    case JointSelector::CONNECT_DISTANCE:
    case JointSelector::CONNECT_ROPE:
    case JointSelector::SET_DISTANCE:
        return 1;
    case JointSelector::CONNECT_SPRING:
    case JointSelector::CONNECT_SLIDER:
        return 3;
    case JointSelector::CONNECT_HINGE:
        return 9;
    case JointSelector::SET_LIMITS:
    case JointSelector::SET_MOTOR:
        return 2;
    default:
        return 0;
    }
}
/// @brief 接続の selector の入力から、接続先を持つ候補を作る。ばねの係数や軸が不正なら INVALID_ARGUMENT。
ManagedBridgeStatus ApplyConnect(JointSelector selector, std::span<const float> values, GameObject& related, JointComponent& candidate)
{
    candidate.enabled = true;
    candidate.type = JointTypeFor(selector);
    candidate.connectedBody.id = related.GetID();
    candidate.connectToParent = false;
    candidate.chainBodies.clear();
    candidate.connected = false;
    if (selector == JointSelector::CONNECT_DISTANCE || selector == JointSelector::CONNECT_ROPE || selector == JointSelector::CONNECT_SPRING) {
        Distance(candidate, values[0]);
    }
    if (selector == JointSelector::CONNECT_SPRING) {
        if (values[1] < 0 || values[2] < 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.spring = values[1];
        candidate.damping = values[2];
    }
    if (selector == JointSelector::CONNECT_HINGE || selector == JointSelector::CONNECT_SLIDER) {
        const math::Vector3 axis{values[0], values[1], values[2]};
        if (!std::isfinite(axis.LengthSq()) || axis.LengthSq() <= 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.axis = axis;
        if (selector == JointSelector::CONNECT_HINGE) {
            candidate.anchor = {values[3], values[4], values[5]};
            candidate.connectedAnchor = {values[6], values[7], values[8]};
        }
    }
    return ManagedBridgeStatus::OK;
}
/// @brief 接続以外の書き込み (有効状態・範囲・モーター・距離) を候補へ反映する。
ManagedBridgeStatus ApplySetting(JointSelector selector, std::span<const float> values, JointComponent& candidate)
{
    switch (selector) {
    case JointSelector::SET_ENABLED:
        if (values[0] != 0 && values[0] != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.enabled = values[0] != 0;
        break;
    case JointSelector::SET_LIMITS:
        candidate.useLimits = true;
        candidate.lowerLimit = std::min(values[0], values[1]);
        candidate.upperLimit = std::max(values[0], values[1]);
        break;
    case JointSelector::CLEAR_LIMITS:
        candidate.useLimits = false;
        break;
    case JointSelector::SET_MOTOR:
        if (values[1] < 0) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        candidate.useMotor = true;
        candidate.motorSpeed = values[0];
        candidate.motorMaxTorque = values[1];
        break;
    case JointSelector::CLEAR_MOTOR:
        candidate.useMotor = false;
        break;
    case JointSelector::SET_DISTANCE:
        Distance(candidate, values[0]);
        break;
    default:
        break;
    }
    return ManagedBridgeStatus::OK;
}
/// @brief Joint の設定値を output へ詰める。
void ReadJoint(const ManagedServiceCall& call, const JointComponent& row, ManagedServiceResult& output)
{
    switch (static_cast<JointSelector>(call.request.index)) {
    case JointSelector::IS_CONNECTED:
        output.integer = row.connected;
        break;
    case JointSelector::GET_ENABLED:
        output.integer = row.enabled;
        break;
    case JointSelector::GET_TYPE:
        output.integer = static_cast<int>(row.type);
        break;
    case JointSelector::GET_CONNECTED_OBJECT:
        output.object = call.scene.GetGameObject(row.connectedBody.id);
        break;
    case JointSelector::GET_DISTANCE:
        output.values = {ScriptProxyFor<ScriptJointProxy>(call.view).GetDistance()};
        break;
    default:
        output.values = {ScriptProxyFor<ScriptJointProxy>(call.view).GetCurrentDistance()};
        break;
    }
}
/// @brief 入力を検証し、候補のコピーへ反映して、検証できたときだけ実体へ書く。
ManagedBridgeStatus WriteJoint(const ManagedServiceCall& call, JointComponent& row, ManagedServiceResult& output)
{
    for (float value : call.values) {
        if (!std::isfinite(value)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
    }
    const auto selector = static_cast<JointSelector>(call.request.index);
    JointComponent candidate = row;
    if (IsConnectSelector(selector)) {
        // 接続系の selector は、両方のオブジェクトに剛体があり、相手が自分でないことを確かめる。
        if (!Body(call.scene, call.target) || !Body(call.scene, *call.related) || call.related == &call.target) {
            output.integer = 0;
            return ManagedBridgeStatus::OK;
        }
        const ManagedBridgeStatus applied = ApplyConnect(selector, call.values, *call.related, candidate);
        if (applied != ManagedBridgeStatus::OK) {
            return applied;
        }
        output.integer = 1;
    } else {
        const ManagedBridgeStatus applied = ApplySetting(selector, call.values, candidate);
        if (applied != ManagedBridgeStatus::OK) {
            return applied;
        }
    }
    row = std::move(candidate);
    return ManagedBridgeStatus::OK;
}
}
bool PrepareJointChain(Scene& scene, GameObject& owner, std::span<GameObject* const> targets,
    float distance, uint32_t iterations, JointComponent& candidate)
{
    if (!Body(scene, owner) || targets.empty() || !std::isfinite(distance) || !iterations || iterations > INT32_MAX) {
        return false;
    }
    std::unordered_set<GameObject*> seen{&owner};
    std::vector<EntityRef> references;
    references.reserve(targets.size());
    for (GameObject* target : targets) {
        if (!target || !Body(scene, *target) || !seen.insert(target).second) {
            return false;
        }
        references.push_back({target->GetID()});
    }
    candidate.type = JointType::Chain;
    candidate.enabled = true;
    candidate.connectedBody.id = EntityID::INVALID;
    candidate.connectToParent = false;
    candidate.chainBodies = std::move(references);
    candidate.solverIterations = static_cast<int>(iterations);
    Distance(candidate, distance);
    candidate.connected = false;
    return true;
}
/// @brief Joint の selector を検査し、読み取りは設定値の取得、書き込みは検証してからの反映を行う。
ManagedBridgeStatus RunManagedJointService(const ManagedServiceCall& call, ManagedServiceResult& result)
{
    const auto& request = call.request;
    // selector の属性表と引数の形を検査する。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<JointSelector>(request.index);
    // 鎖の転送 (BEGIN_CHAIN〜COMMIT_CHAIN) は ManagedJointTransfers が扱うので、この入口には届かない。
    if (request.flags > 1 || !info || IsChainTransfer(selector)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    const bool connect = IsConnectSelector(selector);
    if (read != (info->access == ManagedSelectorAccess::READ) || !call.text.empty() || call.values.size() != JointValueCount(selector)
        || (connect ? !call.related : call.related != nullptr)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 書き込みは Play 中の固定更新だけ。この条件は属性表から引く。
    if (!IsManagedSelectorScopeAllowed(info->scope, call.fixedUpdate)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 対象の JointComponent を取り出す。削除予約中なら NOT_FOUND にする。
    auto* row = call.target.GetComponent<JointComponent>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    // BREAK は Joint を無効にして Component ごと取り除く。結果は返さない。
    if (!read && selector == JointSelector::BREAK) {
        row->enabled = false;
        bool exists = false;
        return ManagedObjectControls::Component(call.target, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT), ManagedBridgeOp::COMPONENT_REMOVE, exists);
    }
    ManagedServiceResult output;
    if (read) {
        ReadJoint(call, *row, output);
    } else {
        const ManagedBridgeStatus written = WriteJoint(call, *row, output);
        if (written != ManagedBridgeStatus::OK) {
            return written;
        }
    }
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
