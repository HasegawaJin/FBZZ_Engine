/// @file    ManagedServiceNavigation.cpp
/// @brief   NavMeshAgent の要求を既存のスクリプト操作と物理 bridge へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../Physics/ManagedPhysicsBridge.hpp"

#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Navigation/ScriptNavigationProxy.hpp>

namespace fbzz::scene::managed_detail {

ManagedBridgeStatus RunManagedNavigationService(ManagedPhysicsBridge& physics, Script& view, GameObject& target,
    GameObject* related, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    ManagedServiceResult& output, bool fixedUpdate)
{
    // 引数を取り出し、対象に NavMeshAgentComponent が付いていることを確かめる。
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    if (!target.GetComponent<NavMeshAgentComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<NavMeshAgentSelector>(request.index)) {
    // 目的地の設定・経路の取り消し・一時停止・再開・ワープ。
    case NavMeshAgentSelector::SET_DESTINATION: {
        if (!MatchesServiceArguments(request, arguments, 0u, 3, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetDestination(math::Vector3{values[0], values[1], values[2]});
        break;
    }
    case NavMeshAgentSelector::CANCEL_PATH: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).CancelPath();
        break;
    }
    case NavMeshAgentSelector::PAUSE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).Pause();
        break;
    }
    case NavMeshAgentSelector::RESUME: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).Resume();
        break;
    }
    case NavMeshAgentSelector::WARP: {
        if (!MatchesServiceArguments(request, arguments, 0u, 3, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto status = physics.MoveWorld(target, {values[0], values[1], values[2]}, fixedUpdate);
        if (status != ManagedBridgeStatus::OK) {
            return status;
        }
        target.GetComponent<NavMeshAgentComponent>()->Stop();
        break;
    }
    // 追従ターゲットの設定と解除。
    case NavMeshAgentSelector::SET_TARGET: {
        if (request.flags != 0u || values.size() != 1 || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!related || !arguments.relatedId) {
            return ManagedBridgeStatus::NOT_FOUND;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetTarget(*related, values[0]);
        break;
    }
    case NavMeshAgentSelector::CLEAR_TARGET: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).ClearTarget();
        break;
    }
    case NavMeshAgentSelector::IS_FOLLOWING_TARGET: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsFollowingTarget());
        break;
    }
    // NavMesh のベイク。
    case NavMeshAgentSelector::BAKE_NAV_MESH: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).BakeNavMesh();
        break;
    }
    // 移動・到達・スタック・残距離・速度の状態の読み取り。
    case NavMeshAgentSelector::IS_PAUSED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsPaused());
        break;
    }
    case NavMeshAgentSelector::IS_MOVING: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsMoving());
        break;
    }
    case NavMeshAgentSelector::HAS_PATH: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).HasPath());
        break;
    }
    case NavMeshAgentSelector::HAS_ARRIVED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).HasArrived());
        break;
    }
    case NavMeshAgentSelector::IS_STUCK: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsStuck());
        break;
    }
    case NavMeshAgentSelector::GET_REMAINING_DISTANCE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetRemainingDistance()};
        break;
    }
    case NavMeshAgentSelector::GET_VELOCITY: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto velocity = ScriptProxyFor<ScriptNavigationProxy>(view).GetVelocity();
        output.values = {velocity.x, velocity.y, velocity.z};
        break;
    }
    // 速度・角速度・停止距離・エリアマスクの読み書きと、目的地の読み取り。
    case NavMeshAgentSelector::SET_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetSpeed(values[0]);
        break;
    }
    case NavMeshAgentSelector::GET_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetSpeed()};
        break;
    }
    case NavMeshAgentSelector::SET_ANGULAR_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetAngularSpeed(values[0]);
        break;
    }
    case NavMeshAgentSelector::GET_ANGULAR_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetAngularSpeed()};
        break;
    }
    case NavMeshAgentSelector::GET_DESTINATION: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto destination = ScriptProxyFor<ScriptNavigationProxy>(view).GetDestination();
        output.values = {destination.x, destination.y, destination.z};
        break;
    }
    case NavMeshAgentSelector::GET_STOPPING_DISTANCE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetStoppingDistance()};
        break;
    }
    case NavMeshAgentSelector::SET_STOPPING_DISTANCE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetStoppingDistance(values[0]);
        break;
    }
    case NavMeshAgentSelector::GET_AREA_MASK: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).GetAreaMask());
        break;
    }
    case NavMeshAgentSelector::SET_AREA_MASK: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!FitsInt(integer)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).SetAreaMask(static_cast<int>(integer));
        break;
    }
    // ターゲットの視認と検出結果。
    case NavMeshAgentSelector::CAN_SEE_TARGET: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).CanSeeTarget());
        break;
    }
    case NavMeshAgentSelector::GET_DETECTED_TARGET: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.object = ScriptProxyFor<ScriptNavigationProxy>(view).GetDetectedTarget();
        break;
    }
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

}
