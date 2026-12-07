/// @file    ManagedServiceMotion.cpp
/// @brief   Animator と NavMeshAgent の要求を既存のスクリプト操作へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-11-21
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceSelectors.hpp"
#include "../Physics/ManagedPhysicsBridge.hpp"

#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Navigation/NavMeshAgentComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptAnimatorProxy.hpp>
#include <Engine/Scene/ScriptProxy/Navigation/ScriptNavigationProxy.hpp>

namespace fbzz::scene::managed_detail {

/// 各 case の selector は契約 (ManagedServiceSelectors.inl) の名前で書く。読み取りかどうかと Play 中だけの制約は、契約と受け取り口 (ManagedScriptNativeDispatch) が持つ。
ManagedBridgeStatus RunManagedAnimatorService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    if (!target.GetComponent<AnimatorComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<AnimatorSelector>(request.index)) {
    case AnimatorSelector::SET_FLOAT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetFloat(text[0], values[0]);
        break;
    }
    case AnimatorSelector::GET_FLOAT: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetFloat(text[0])};
        break;
    }
    case AnimatorSelector::SET_INT: {
        if (request.flags != 0u || !values.empty() || text.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!FitsInt(integer)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetInt(text[0], static_cast<int>(integer));
        break;
    }
    case AnimatorSelector::GET_INT: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetInt(text[0]));
        break;
    }
    case AnimatorSelector::SET_BOOL: {
        if (request.flags != 0u || !values.empty() || text.size() != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetBool(text[0], integer != 0);
        break;
    }
    case AnimatorSelector::GET_BOOL: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetBool(text[0]));
        break;
    }
    case AnimatorSelector::SET_TRIGGER: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetTrigger(text[0]);
        break;
    }
    case AnimatorSelector::IS_IN_STATE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsInState(text[0]));
        break;
    }
    case AnimatorSelector::GET_NORMALIZED_TIME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetNormalizedTime()};
        break;
    }
    case AnimatorSelector::GET_CURRENT_STATE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetCurrentState());
        break;
    }
    case AnimatorSelector::GET_BLEND_TO_STATE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetBlendToState());
        break;
    }
    case AnimatorSelector::GET_BLEND_TO_NORMALIZED_TIME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetBlendToNormalizedTime()};
        break;
    }
    case AnimatorSelector::GET_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSpeed()};
        break;
    }
    case AnimatorSelector::IS_PLAYING: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsPlaying());
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_POSITION: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaPosition();
        output.values = {value.x, value.y, value.z};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_ROTATION: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaRotation();
        output.values = {value.x, value.y, value.z, value.w};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_WORLD_DELTA: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionWorldDelta();
        output.values = {value.x, value.y, value.z};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_WORLD_VELOCITY: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionWorldVelocity();
        output.values = {value.x, value.y, value.z};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_TIME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaTime()};
        break;
    }
    case AnimatorSelector::IS_ROOT_MOTION_APPLIED_BY_ENGINE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsRootMotionAppliedByEngine());
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_MODE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionMode());
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_POSITION_SCALE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionPositionScale()};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_ROTATION_SCALE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionRotationScale()};
        break;
    }
    case AnimatorSelector::GET_ROOT_MOTION_NODE_NAME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionNodeName());
        break;
    }
    case AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.blendWeights = target.GetComponent<AnimatorComponent>()->currentBlendWeights;
        break;
    }
    case AnimatorSelector::SET_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetSpeed(values[0]);
        break;
    }
    case AnimatorSelector::SET_LOCAL_TIME_SCALE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (values[0] < 0 || values[0] > 8) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetLocalTimeScale(values[0]);
        break;
    }
    case AnimatorSelector::PLAY: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).Play(text[0]);
        break;
    }
    case AnimatorSelector::SET_PLAYING: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetPlaying(integer != 0);
        break;
    }
    case AnimatorSelector::SET_LAYER_WEIGHT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetLayerWeight(text[0], values[0]);
        break;
    }
    case AnimatorSelector::GET_LAYER_WEIGHT: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerWeight(text[0])};
        break;
    }
    case AnimatorSelector::GET_LAYER_STATE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerState(text[0]));
        break;
    }
    case AnimatorSelector::IS_LAYER_IN_STATE: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 2)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsLayerInState(text[0], text[1]));
        break;
    }
    case AnimatorSelector::PLAY_LAYER_STATE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 2)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).PlayLayerState(text[0], text[1]);
        break;
    }
    case AnimatorSelector::SET_LAYER_MASK: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 2)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetLayerMask(text[0], text[1]);
        break;
    }
    case AnimatorSelector::GET_LAYER_MASK: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerMask(text[0]));
        break;
    }
    case AnimatorSelector::PLAY_SLOT: {
        if (request.flags != 0u || values.size() != 3 || text.size() != 3) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (integer != 0 && integer != 1) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).PlaySlot(text[0], text[1], text[2], values[0], values[1], values[2], integer != 0);
        break;
    }
    case AnimatorSelector::STOP_SLOT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).StopSlot(text[0], values[0]);
        break;
    }
    case AnimatorSelector::IS_SLOT_PLAYING: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsSlotPlaying(text[0]));
        break;
    }
    case AnimatorSelector::GET_SLOT_WEIGHT: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSlotWeight(text[0])};
        break;
    }
    case AnimatorSelector::SET_SLOT_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetSlotSpeed(text[0], values[0]);
        break;
    }
    case AnimatorSelector::GET_SLOT_TIME: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSlotTime(text[0])};
        break;
    }
    case AnimatorSelector::SET_STATE_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetStateSpeed(text[0], values[0]);
        break;
    }
    case AnimatorSelector::GET_STATE_SPEED: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetStateSpeed(text[0])};
        break;
    }
    case AnimatorSelector::SET_MORPH_WEIGHT: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetMorphWeight(text[0], values[0]);
        break;
    }
    case AnimatorSelector::GET_MORPH_WEIGHT: {
        if (!MatchesServiceArguments(request, arguments, 1u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetMorphWeight(text[0])};
        break;
    }
    case AnimatorSelector::SET_ROOT_MOTION_MODE: {
        if (request.flags != 0u || !values.empty() || !text.empty()) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!FitsInt(integer)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (arguments.relatedId) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionMode(static_cast<int>(integer));
        break;
    }
    case AnimatorSelector::SET_ROOT_MOTION_POSITION_SCALE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionPositionScale(values[0]);
        break;
    }
    case AnimatorSelector::SET_ROOT_MOTION_ROTATION_SCALE: {
        if (!MatchesServiceArguments(request, arguments, 0u, 1, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionRotationScale(values[0]);
        break;
    }
    case AnimatorSelector::SET_ROOT_MOTION_NODE_NAME: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionNodeName(text[0]);
        break;
    }
    case AnimatorSelector::SET_UPDATE_LOD: {
        if (request.flags != 0u || values.size() != 4 || !text.empty() || arguments.relatedId
            || (integer != 0 && integer != 1)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        if (!target.GetComponent<AnimatorComponent>()->SetUpdateLod(integer != 0, values[0], values[1], values[2], values[3])) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        break;
    }
    default: return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

ManagedBridgeStatus RunManagedNavigationService(ManagedPhysicsBridge& physics, Script& view, GameObject& target,
    GameObject* related, const ManagedBridgeRequest& request, const ManagedServiceArguments& arguments,
    ManagedServiceResult& output, bool fixedUpdate)
{
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    if (!target.GetComponent<NavMeshAgentComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<NavMeshAgentSelector>(request.index)) {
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
    case NavMeshAgentSelector::BAKE_NAV_MESH: {
        if (!MatchesServiceArguments(request, arguments, 0u, 0, 0)) {
            return ManagedBridgeStatus::INVALID_ARGUMENT;
        }
        ScriptProxyFor<ScriptNavigationProxy>(view).BakeNavMesh();
        break;
    }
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
    default: return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

}
