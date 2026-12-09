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
    case NavMeshAgentSelector::SET_DESTINATION:
        return RunWithArguments(request, arguments, 0u, 3, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).SetDestination(math::Vector3{values[0], values[1], values[2]}); });
    case NavMeshAgentSelector::CANCEL_PATH:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ScriptProxyFor<ScriptNavigationProxy>(view).CancelPath(); });
    case NavMeshAgentSelector::PAUSE:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ScriptProxyFor<ScriptNavigationProxy>(view).Pause(); });
    case NavMeshAgentSelector::RESUME:
        return RunWithArguments(request, arguments, 0u, 0, 0, [&] { ScriptProxyFor<ScriptNavigationProxy>(view).Resume(); });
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
    case NavMeshAgentSelector::CLEAR_TARGET:
        return RunWithArguments(request, arguments, 0u, 0, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).ClearTarget(); });
    case NavMeshAgentSelector::IS_FOLLOWING_TARGET:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsFollowingTarget()); });
    // NavMesh のベイク。
    case NavMeshAgentSelector::BAKE_NAV_MESH:
        return RunWithArguments(request, arguments, 0u, 0, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).BakeNavMesh(); });
    // 移動・到達・スタック・残距離・速度の状態の読み取り。
    case NavMeshAgentSelector::IS_PAUSED:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsPaused()); });
    case NavMeshAgentSelector::IS_MOVING:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsMoving()); });
    case NavMeshAgentSelector::HAS_PATH:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).HasPath()); });
    case NavMeshAgentSelector::HAS_ARRIVED:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).HasArrived()); });
    case NavMeshAgentSelector::IS_STUCK:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).IsStuck()); });
    case NavMeshAgentSelector::GET_REMAINING_DISTANCE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetRemainingDistance()}; });
    case NavMeshAgentSelector::GET_VELOCITY:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto velocity = ScriptProxyFor<ScriptNavigationProxy>(view).GetVelocity();
            output.values = {velocity.x, velocity.y, velocity.z};
        });
    // 速度・角速度・停止距離・エリアマスクの読み書きと、目的地の読み取り。
    case NavMeshAgentSelector::SET_SPEED:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).SetSpeed(values[0]); });
    case NavMeshAgentSelector::GET_SPEED:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetSpeed()}; });
    case NavMeshAgentSelector::SET_ANGULAR_SPEED:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).SetAngularSpeed(values[0]); });
    case NavMeshAgentSelector::GET_ANGULAR_SPEED:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetAngularSpeed()}; });
    case NavMeshAgentSelector::GET_DESTINATION:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto destination = ScriptProxyFor<ScriptNavigationProxy>(view).GetDestination();
            output.values = {destination.x, destination.y, destination.z};
        });
    case NavMeshAgentSelector::GET_STOPPING_DISTANCE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptNavigationProxy>(view).GetStoppingDistance()}; });
    case NavMeshAgentSelector::SET_STOPPING_DISTANCE:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).SetStoppingDistance(values[0]); });
    case NavMeshAgentSelector::GET_AREA_MASK:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).GetAreaMask()); });
    case NavMeshAgentSelector::SET_AREA_MASK:
        return RunWithIntArgument(request, arguments, 0, 0,
            [&] { ScriptProxyFor<ScriptNavigationProxy>(view).SetAreaMask(static_cast<int>(integer)); });
    // ターゲットの視認と検出結果。
    case NavMeshAgentSelector::CAN_SEE_TARGET:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptNavigationProxy>(view).CanSeeTarget()); });
    case NavMeshAgentSelector::GET_DETECTED_TARGET:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.object = ScriptProxyFor<ScriptNavigationProxy>(view).GetDetectedTarget(); });
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

}
