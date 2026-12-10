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

namespace {

/// Animator サービス 1 回分の実行文脈。表の各項目が使う入出力と Proxy を束ねる。
struct AnimatorCall {
    ScriptAnimatorProxy proxy;
    GameObject& target;
    const ManagedServiceArguments& arguments;
    ManagedServiceResult& output;

    const std::string& Text(std::size_t index) const { return arguments.text[index]; }
    float Value(std::size_t index) const { return arguments.values[index]; }
    int64_t Integer() const { return arguments.integer; }
    void OutFloat(float value) { output.values = {value}; }
    void OutInt(int64_t value) { output.integer = value; }
    template<class T>
    void OutText(T&& value) { output.text.emplace_back(std::forward<T>(value)); }
    template<class Vec>
    void OutVec(const Vec& value)
    {
        output.values.clear();
        output.values.push_back(value.x);
        output.values.push_back(value.y);
        output.values.push_back(value.z);
        if constexpr (requires { value.w; }) {
            output.values.push_back(value.w);
        }
    }
};

/// 整数引数の検証方式。PLAIN は整数 0 を要求し、INT は int に収まる値、BOOL は 0 か 1 を受ける。
enum class AnimatorArgs : uint8_t { PLAIN, INT, BOOL };

/// selector ごとの引数の形と処理。flags は読み取りなら 1、書き込みなら 0 (INT / BOOL は常に 0)。
struct AnimatorEntry {
    AnimatorSelector selector;
    AnimatorArgs args;
    uint32_t flags;
    uint8_t floatCount;
    uint8_t stringCount;
    void (*run)(AnimatorCall&);
};

/// 引数の形が合うだけで実行できる selector の表。形の検証と実行は RunAnimatorEntry が行う。
constexpr AnimatorEntry kAnimatorEntries[] = {
    // パラメーター (Float・Int・Bool・Trigger) の書き込みと読み取り。
    {AnimatorSelector::SET_FLOAT, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.SetFloat(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::GET_FLOAT, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetFloat(c.Text(0))); }},
    {AnimatorSelector::SET_INT, AnimatorArgs::INT, 0u, 0, 1, [](AnimatorCall& c) { c.proxy.SetInt(c.Text(0), static_cast<int>(c.Integer())); }},
    {AnimatorSelector::GET_INT, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.GetInt(c.Text(0)))); }},
    {AnimatorSelector::SET_BOOL, AnimatorArgs::BOOL, 0u, 0, 1, [](AnimatorCall& c) { c.proxy.SetBool(c.Text(0), c.Integer() != 0); }},
    {AnimatorSelector::GET_BOOL, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.GetBool(c.Text(0)))); }},
    {AnimatorSelector::SET_TRIGGER, AnimatorArgs::PLAIN, 0u, 0, 1, [](AnimatorCall& c) { c.proxy.SetTrigger(c.Text(0)); }},
    // 再生中の状態・ブレンド・速度の読み取り。
    {AnimatorSelector::IS_IN_STATE, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.IsInState(c.Text(0)))); }},
    {AnimatorSelector::GET_NORMALIZED_TIME, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetNormalizedTime()); }},
    {AnimatorSelector::GET_CURRENT_STATE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutText(c.proxy.GetCurrentState()); }},
    {AnimatorSelector::GET_BLEND_TO_STATE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutText(c.proxy.GetBlendToState()); }},
    {AnimatorSelector::GET_BLEND_TO_NORMALIZED_TIME, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetBlendToNormalizedTime()); }},
    {AnimatorSelector::GET_SPEED, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetSpeed()); }},
    {AnimatorSelector::IS_PLAYING, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.IsPlaying())); }},
    // ルートモーションの結果と設定の読み取り。
    {AnimatorSelector::GET_ROOT_MOTION_DELTA_POSITION, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutVec(c.proxy.GetRootMotionDeltaPosition()); }},
    {AnimatorSelector::GET_ROOT_MOTION_DELTA_ROTATION, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutVec(c.proxy.GetRootMotionDeltaRotation()); }},
    {AnimatorSelector::GET_ROOT_MOTION_WORLD_DELTA, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutVec(c.proxy.GetRootMotionWorldDelta()); }},
    {AnimatorSelector::GET_ROOT_MOTION_WORLD_VELOCITY, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutVec(c.proxy.GetRootMotionWorldVelocity()); }},
    {AnimatorSelector::GET_ROOT_MOTION_DELTA_TIME, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetRootMotionDeltaTime()); }},
    {AnimatorSelector::IS_ROOT_MOTION_APPLIED_BY_ENGINE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.IsRootMotionAppliedByEngine())); }},
    {AnimatorSelector::GET_ROOT_MOTION_MODE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.GetRootMotionMode())); }},
    {AnimatorSelector::GET_ROOT_MOTION_POSITION_SCALE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetRootMotionPositionScale()); }},
    {AnimatorSelector::GET_ROOT_MOTION_ROTATION_SCALE, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetRootMotionRotationScale()); }},
    {AnimatorSelector::GET_ROOT_MOTION_NODE_NAME, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.OutText(c.proxy.GetRootMotionNodeName()); }},
    // ブレンドの重みの読み取りと、再生速度・再生状態の書き込み。
    {AnimatorSelector::GET_CURRENT_BLEND_WEIGHTS, AnimatorArgs::PLAIN, 1u, 0, 0, [](AnimatorCall& c) { c.output.blendWeights = c.target.GetComponent<AnimatorComponent>()->currentBlendWeights; }},
    {AnimatorSelector::SET_SPEED, AnimatorArgs::PLAIN, 0u, 1, 0, [](AnimatorCall& c) { c.proxy.SetSpeed(c.Value(0)); }},
    {AnimatorSelector::PLAY, AnimatorArgs::PLAIN, 0u, 0, 1, [](AnimatorCall& c) { c.proxy.Play(c.Text(0)); }},
    {AnimatorSelector::SET_PLAYING, AnimatorArgs::BOOL, 0u, 0, 0, [](AnimatorCall& c) { c.proxy.SetPlaying(c.Integer() != 0); }},
    // レイヤーの重み・状態・マスク。
    {AnimatorSelector::SET_LAYER_WEIGHT, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.SetLayerWeight(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::GET_LAYER_WEIGHT, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetLayerWeight(c.Text(0))); }},
    {AnimatorSelector::GET_LAYER_STATE, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutText(c.proxy.GetLayerState(c.Text(0))); }},
    {AnimatorSelector::IS_LAYER_IN_STATE, AnimatorArgs::PLAIN, 1u, 0, 2, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.IsLayerInState(c.Text(0), c.Text(1)))); }},
    {AnimatorSelector::PLAY_LAYER_STATE, AnimatorArgs::PLAIN, 0u, 0, 2, [](AnimatorCall& c) { c.proxy.PlayLayerState(c.Text(0), c.Text(1)); }},
    {AnimatorSelector::SET_LAYER_MASK, AnimatorArgs::PLAIN, 0u, 0, 2, [](AnimatorCall& c) { c.proxy.SetLayerMask(c.Text(0), c.Text(1)); }},
    {AnimatorSelector::GET_LAYER_MASK, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutText(c.proxy.GetLayerMask(c.Text(0))); }},
    // スロットの再生・停止・状態の読み取り。
    {AnimatorSelector::PLAY_SLOT, AnimatorArgs::BOOL, 0u, 3, 3, [](AnimatorCall& c) { c.proxy.PlaySlot(c.Text(0), c.Text(1), c.Text(2), c.Value(0), c.Value(1), c.Value(2), c.Integer() != 0); }},
    {AnimatorSelector::STOP_SLOT, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.StopSlot(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::IS_SLOT_PLAYING, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutInt(static_cast<int64_t>(c.proxy.IsSlotPlaying(c.Text(0)))); }},
    {AnimatorSelector::GET_SLOT_WEIGHT, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetSlotWeight(c.Text(0))); }},
    {AnimatorSelector::SET_SLOT_SPEED, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.SetSlotSpeed(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::GET_SLOT_TIME, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetSlotTime(c.Text(0))); }},
    // 状態ごとの速度と、モーフの重み。
    {AnimatorSelector::SET_STATE_SPEED, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.SetStateSpeed(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::GET_STATE_SPEED, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetStateSpeed(c.Text(0))); }},
    {AnimatorSelector::SET_MORPH_WEIGHT, AnimatorArgs::PLAIN, 0u, 1, 1, [](AnimatorCall& c) { c.proxy.SetMorphWeight(c.Text(0), c.Value(0)); }},
    {AnimatorSelector::GET_MORPH_WEIGHT, AnimatorArgs::PLAIN, 1u, 0, 1, [](AnimatorCall& c) { c.OutFloat(c.proxy.GetMorphWeight(c.Text(0))); }},
    // ルートモーションの設定。
    {AnimatorSelector::SET_ROOT_MOTION_MODE, AnimatorArgs::INT, 0u, 0, 0, [](AnimatorCall& c) { c.proxy.SetRootMotionMode(static_cast<int>(c.Integer())); }},
    {AnimatorSelector::SET_ROOT_MOTION_POSITION_SCALE, AnimatorArgs::PLAIN, 0u, 1, 0, [](AnimatorCall& c) { c.proxy.SetRootMotionPositionScale(c.Value(0)); }},
    {AnimatorSelector::SET_ROOT_MOTION_ROTATION_SCALE, AnimatorArgs::PLAIN, 0u, 1, 0, [](AnimatorCall& c) { c.proxy.SetRootMotionRotationScale(c.Value(0)); }},
    {AnimatorSelector::SET_ROOT_MOTION_NODE_NAME, AnimatorArgs::PLAIN, 0u, 0, 1, [](AnimatorCall& c) { c.proxy.SetRootMotionNodeName(c.Text(0)); }},
};

/// 表の 1 項目について、整数引数の検証方式に合わせて引数の形を確かめてから実行する。
ManagedBridgeStatus RunAnimatorEntry(const AnimatorEntry& entry, AnimatorCall& call, const ManagedBridgeRequest& request)
{
    const auto action = [&] { entry.run(call); };
    if (entry.args == AnimatorArgs::INT) {
        return RunWithIntArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
    }
    if (entry.args == AnimatorArgs::BOOL) {
        return RunWithBoolArgument(request, call.arguments, entry.floatCount, entry.stringCount, action);
    }
    return RunWithArguments(request, call.arguments, entry.flags, entry.floatCount, entry.stringCount, action);
}

/// 範囲の確認が要る SetLocalTimeScale。形が合い、値が 0 から 8 のときだけ設定する。
ManagedBridgeStatus RunSetLocalTimeScale(AnimatorCall& call, const ManagedBridgeRequest& request)
{
    if (!MatchesServiceArguments(request, call.arguments, 0u, 1, 0)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    if (call.Value(0) < 0 || call.Value(0) > 8) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    call.proxy.SetLocalTimeScale(call.Value(0));
    return ManagedBridgeStatus::OK;
}

/// 設定の成否が結果になる SetUpdateLod。形が合わない、または設定が拒否されたら INVALID_ARGUMENT。
ManagedBridgeStatus RunSetUpdateLod(AnimatorCall& call, const ManagedBridgeRequest& request)
{
    const auto& arguments = call.arguments;
    if (request.flags != 0u || arguments.values.size() != 4 || !arguments.text.empty() || arguments.relatedId
        || (arguments.integer != 0 && arguments.integer != 1)) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    auto* animator = call.target.GetComponent<AnimatorComponent>();
    if (!animator->SetUpdateLod(arguments.integer != 0, call.Value(0), call.Value(1), call.Value(2), call.Value(3))) {
        return ManagedBridgeStatus::INVALID_ARGUMENT;
    }
    return ManagedBridgeStatus::OK;
}

}

/// 各 selector は契約 (ManagedServiceSelectors.inl) の名前で表に書く。読み取りかどうかと Play 中だけの制約は、契約と受け取り口 (ManagedScriptNativeDispatch) が持つ。
ManagedBridgeStatus RunManagedAnimatorService(Script& view, GameObject& target, const ManagedBridgeRequest& request,
    const ManagedServiceArguments& arguments, ManagedServiceResult& output)
{
    if (!target.GetComponent<AnimatorComponent>()) {
        return ManagedBridgeStatus::NOT_FOUND;
    }
    AnimatorCall call{ScriptProxyFor<ScriptAnimatorProxy>(view), target, arguments, output};
    const auto selector = static_cast<AnimatorSelector>(request.index);
    for (const AnimatorEntry& entry : kAnimatorEntries) {
        if (entry.selector == selector) {
            return RunAnimatorEntry(entry, call, request);
        }
    }
    if (selector == AnimatorSelector::SET_LOCAL_TIME_SCALE) {
        return RunSetLocalTimeScale(call, request);
    }
    if (selector == AnimatorSelector::SET_UPDATE_LOD) {
        return RunSetUpdateLod(call, request);
    }
    return ManagedBridgeStatus::UNSUPPORTED;
}

}
