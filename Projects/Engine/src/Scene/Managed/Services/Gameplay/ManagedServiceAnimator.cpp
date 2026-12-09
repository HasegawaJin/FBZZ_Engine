/// @file    ManagedServiceAnimator.cpp
/// @brief   Animator の要求を既存のスクリプト操作へ転送する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "../ManagedServiceRoutes.hpp"
#include "../ManagedServiceSelectors.hpp"

#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/Script.hpp>
#include <Engine/Scene/ScriptProxy/Animation/ScriptAnimatorProxy.hpp>

namespace fbzz::scene::managed_detail {

/// 各 case の selector は契約 (ManagedServiceSelectors.inl) の名前で書く。読み取りかどうかと Play 中だけの制約は、契約と受け取り口 (ManagedScriptNativeDispatch) が持つ。
ManagedBridgeStatus RunManagedAnimatorService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    // 引数を取り出し、対象に AnimatorComponent が付いていることを確かめる。
    const auto& values = arguments.values;
    const auto& text = arguments.text;
    const int64_t integer = arguments.integer;
    if (!target.GetComponent<AnimatorComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    switch (static_cast<AnimatorSelector>(request.index)) {
    // パラメーター (Float・Int・Bool・Trigger) の書き込みと読み取り。
    case AnimatorSelector::SET_FLOAT:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetFloat(text[0], values[0]); });
    case AnimatorSelector::GET_FLOAT:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetFloat(text[0])}; });
    case AnimatorSelector::SET_INT:
        return RunWithIntArgument(request, arguments, 0, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetInt(text[0], static_cast<int>(integer)); });
    case AnimatorSelector::GET_INT:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetInt(text[0])); });
    case AnimatorSelector::SET_BOOL:
        return RunWithBoolArgument(request, arguments, 0, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetBool(text[0], integer != 0); });
    case AnimatorSelector::GET_BOOL:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetBool(text[0])); });
    case AnimatorSelector::SET_TRIGGER:
        return RunWithArguments(request, arguments, 0u, 0, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetTrigger(text[0]); });
    // 再生中の状態・ブレンド・速度の読み取り。
    case AnimatorSelector::IS_IN_STATE:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsInState(text[0])); });
    case AnimatorSelector::GET_NORMALIZED_TIME:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetNormalizedTime()}; });
    case AnimatorSelector::GET_CURRENT_STATE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetCurrentState()); });
    case AnimatorSelector::GET_BLEND_TO_STATE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetBlendToState()); });
    case AnimatorSelector::GET_BLEND_TO_NORMALIZED_TIME:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetBlendToNormalizedTime()}; });
    case AnimatorSelector::GET_SPEED:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSpeed()}; });
    case AnimatorSelector::IS_PLAYING:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsPlaying()); });
    // ルートモーションの結果と設定の読み取り。
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_POSITION:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaPosition();
            output.values = {value.x, value.y, value.z};
        });
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_ROTATION:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaRotation();
            output.values = {value.x, value.y, value.z, value.w};
        });
    case AnimatorSelector::GET_ROOT_MOTION_WORLD_DELTA:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionWorldDelta();
            output.values = {value.x, value.y, value.z};
        });
    case AnimatorSelector::GET_ROOT_MOTION_WORLD_VELOCITY:
        return RunWithArguments(request, arguments, 1u, 0, 0, [&] {
            const auto value = ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionWorldVelocity();
            output.values = {value.x, value.y, value.z};
        });
    case AnimatorSelector::GET_ROOT_MOTION_DELTA_TIME:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionDeltaTime()}; });
    case AnimatorSelector::IS_ROOT_MOTION_APPLIED_BY_ENGINE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsRootMotionAppliedByEngine()); });
    case AnimatorSelector::GET_ROOT_MOTION_MODE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionMode()); });
    case AnimatorSelector::GET_ROOT_MOTION_POSITION_SCALE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionPositionScale()}; });
    case AnimatorSelector::GET_ROOT_MOTION_ROTATION_SCALE:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionRotationScale()}; });
    case AnimatorSelector::GET_ROOT_MOTION_NODE_NAME:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetRootMotionNodeName()); });
    // ブレンドの重みの読み取りと、再生速度・再生状態の書き込み。
    case AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS:
        return RunWithArguments(request, arguments, 1u, 0, 0,
            [&] { output.blendWeights = target.GetComponent<AnimatorComponent>()->currentBlendWeights; });
    case AnimatorSelector::SET_SPEED:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetSpeed(values[0]); });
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
    case AnimatorSelector::PLAY:
        return RunWithArguments(request, arguments, 0u, 0, 1, [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).Play(text[0]); });
    case AnimatorSelector::SET_PLAYING:
        return RunWithBoolArgument(request, arguments, 0, 0,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetPlaying(integer != 0); });
    // レイヤーの重み・状態・マスク。
    case AnimatorSelector::SET_LAYER_WEIGHT:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetLayerWeight(text[0], values[0]); });
    case AnimatorSelector::GET_LAYER_WEIGHT:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerWeight(text[0])}; });
    case AnimatorSelector::GET_LAYER_STATE:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerState(text[0])); });
    case AnimatorSelector::IS_LAYER_IN_STATE:
        return RunWithArguments(request, arguments, 1u, 0, 2,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsLayerInState(text[0], text[1])); });
    case AnimatorSelector::PLAY_LAYER_STATE:
        return RunWithArguments(request, arguments, 0u, 0, 2,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).PlayLayerState(text[0], text[1]); });
    case AnimatorSelector::SET_LAYER_MASK:
        return RunWithArguments(request, arguments, 0u, 0, 2,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetLayerMask(text[0], text[1]); });
    case AnimatorSelector::GET_LAYER_MASK:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.text.emplace_back(ScriptProxyFor<ScriptAnimatorProxy>(view).GetLayerMask(text[0])); });
    // スロットの再生・停止・状態の読み取り。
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
    case AnimatorSelector::STOP_SLOT:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).StopSlot(text[0], values[0]); });
    case AnimatorSelector::IS_SLOT_PLAYING:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.integer = static_cast<int64_t>(ScriptProxyFor<ScriptAnimatorProxy>(view).IsSlotPlaying(text[0])); });
    case AnimatorSelector::GET_SLOT_WEIGHT:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSlotWeight(text[0])}; });
    case AnimatorSelector::SET_SLOT_SPEED:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetSlotSpeed(text[0], values[0]); });
    case AnimatorSelector::GET_SLOT_TIME:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetSlotTime(text[0])}; });
    // 状態ごとの速度と、モーフの重み。
    case AnimatorSelector::SET_STATE_SPEED:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetStateSpeed(text[0], values[0]); });
    case AnimatorSelector::GET_STATE_SPEED:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetStateSpeed(text[0])}; });
    case AnimatorSelector::SET_MORPH_WEIGHT:
        return RunWithArguments(request, arguments, 0u, 1, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetMorphWeight(text[0], values[0]); });
    case AnimatorSelector::GET_MORPH_WEIGHT:
        return RunWithArguments(request, arguments, 1u, 0, 1,
            [&] { output.values = {ScriptProxyFor<ScriptAnimatorProxy>(view).GetMorphWeight(text[0])}; });
    // ルートモーションの設定と、更新 LOD。
    case AnimatorSelector::SET_ROOT_MOTION_MODE:
        return RunWithIntArgument(request, arguments, 0, 0,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionMode(static_cast<int>(integer)); });
    case AnimatorSelector::SET_ROOT_MOTION_POSITION_SCALE:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionPositionScale(values[0]); });
    case AnimatorSelector::SET_ROOT_MOTION_ROTATION_SCALE:
        return RunWithArguments(request, arguments, 0u, 1, 0,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionRotationScale(values[0]); });
    case AnimatorSelector::SET_ROOT_MOTION_NODE_NAME:
        return RunWithArguments(request, arguments, 0u, 0, 1,
            [&] { ScriptProxyFor<ScriptAnimatorProxy>(view).SetRootMotionNodeName(text[0]); });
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
    default:
        return ManagedBridgeStatus::UNSUPPORTED;
    }
    return ManagedBridgeStatus::OK;
}

}
