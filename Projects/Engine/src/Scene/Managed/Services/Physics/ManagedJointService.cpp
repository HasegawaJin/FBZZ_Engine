/// @file    ManagedJointService.cpp
/// @brief   Joint の入力を全検証し、既存 row と World 宣言を一度だけ変更する。
/// @author  Hasegawa Jin
/// @date    2026-10-06
#include "ManagedJointService.hpp"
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
ManagedBridgeStatus RunManagedJointService(Scene& scene, Script& proxy, GameObject& owner, GameObject* related,
    const ManagedBridgeRequest& request, std::span<const float> values, std::span<const std::string> text, ManagedServiceResult& result, bool fixed)
{
    // selector の属性表と引数の形を検査する。
    const ManagedSelectorInfo* info = FindManagedSelector(request.op, request.index);
    const auto selector = static_cast<JointSelector>(request.index);
    // 鎖の転送 (BEGIN_CHAIN〜COMMIT_CHAIN) は ManagedJointTransfers が扱うので、この入口には届かない。
    if (request.flags > 1 || !info || IsChainTransfer(selector)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    const bool read = request.flags == 1;
    const bool connect = IsConnectSelector(selector);
    if (read != (info->access == ManagedSelectorAccess::READ) || !text.empty() || values.size() != JointValueCount(selector)
        || (connect ? !related : related != nullptr)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    // 書き込みは Play 中の固定更新だけ。この条件は属性表から引く。
    if (!IsManagedSelectorScopeAllowed(info->scope, fixed)) {
        return ManagedBridgeStatus::INVALID_SCOPE;
    }
    // 対象の JointComponent を取り出す。削除予約中なら NOT_FOUND にする。
    auto* row = owner.GetComponent<JointComponent>();
    if (!row || ManagedObjectControls::IsPendingComponentRemoval(owner, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT))) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    ManagedServiceResult output;
    // 読み取りは設定値を結果へ詰め、書き込みは検証してから反映する。
    if (read) {
        switch (selector) {
        case JointSelector::IS_CONNECTED:
            output.integer = row->connected;
            break;
        case JointSelector::GET_ENABLED:
            output.integer = row->enabled;
            break;
        case JointSelector::GET_TYPE:
            output.integer = static_cast<int>(row->type);
            break;
        case JointSelector::GET_CONNECTED_OBJECT:
            output.object = scene.GetGameObject(row->connectedBody.id);
            break;
        case JointSelector::GET_DISTANCE:
            output.values = {ScriptProxyFor<ScriptJointProxy>(proxy).GetDistance()};
            break;
        default:
            output.values = {ScriptProxyFor<ScriptJointProxy>(proxy).GetCurrentDistance()};
            break;
        }
    } else {
        // 書き込み: 入力値が有限であることを確かめる。
        for (float value : values) {
            if (!std::isfinite(value)) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
        }
        // 接続系の selector は、両方のオブジェクトに剛体があり、相手が自分でないことを確かめる。
        if (connect && (!Body(scene, owner) || !Body(scene, *related) || related == &owner)) {
            output.integer = 0;
            result = std::move(output);
            return ManagedBridgeStatus::OK;
        }
        // 候補のコピーへ設定を反映し、検証できたときだけ実体へ書く。
        JointComponent candidate = *row;
        if (connect) {
            candidate.enabled = true;
            candidate.type = JointTypeFor(selector);
            candidate.connectedBody.id = related->GetID();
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
            output.integer = 1;
        } else if (selector == JointSelector::SET_ENABLED) {
            if (values[0] != 0 && values[0] != 1) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            candidate.enabled = values[0] != 0;
        } else if (selector == JointSelector::BREAK) {
            row->enabled = false;
            bool exists = false;
            return ManagedObjectControls::Component(owner, static_cast<uint32_t>(ManagedNativeComponentKind::JOINT), ManagedBridgeOp::COMPONENT_REMOVE, exists);
        } else if (selector == JointSelector::SET_LIMITS) {
            candidate.useLimits = true;
            candidate.lowerLimit = std::min(values[0], values[1]);
            candidate.upperLimit = std::max(values[0], values[1]);
        } else if (selector == JointSelector::CLEAR_LIMITS) {
            candidate.useLimits = false;
        } else if (selector == JointSelector::SET_MOTOR) {
            if (values[1] < 0) {
                return ManagedBridgeStatus::INVALID_ARGUMENT;
            }
            candidate.useMotor = true;
            candidate.motorSpeed = values[0];
            candidate.motorMaxTorque = values[1];
        } else if (selector == JointSelector::CLEAR_MOTOR) {
            candidate.useMotor = false;
        } else if (selector == JointSelector::SET_DISTANCE) {
            Distance(candidate, values[0]);
        }
        *row = std::move(candidate);
    }
    // 結果を確定する。
    result = std::move(output);
    return ManagedBridgeStatus::OK;
}
} // namespace fbzz::scene::managed_detail
