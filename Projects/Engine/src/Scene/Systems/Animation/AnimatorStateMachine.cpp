/// @file    AnimatorStateMachine.cpp
/// @brief   ステートマシンの遷移判定・進行と、ポーズブレンド中の割り込み。
/// @author  Hasegawa Jin
/// @date    2026-12-06
/// @note AnimatorSystem.cpp から役割ごとに分けた。関数の中身と呼び出し順は変えていない。
#include "AnimatorSystemInternal.hpp"
#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::scene {


namespace animator_system_detail {

namespace {

AnimatorParameter* FindParam(AnimatorComponent& animator, const std::string& paramName)
{
    for (auto& p : animator.parameters)
        if (p.name == paramName) {
            return &p;
        }
    return nullptr;
}

/// @return param が nullptr なら false。
bool CheckCondition(const AnimatorCondition& cond, const AnimatorParameter* param)
{
    if (!param) {
        return false;
    }

    switch (cond.op) {
    case ConditionOp::Greater:
        if (param->type == ParamType::Int) {
            return static_cast<float>(param->intValue) > cond.threshold;
        }
        return param->floatValue > cond.threshold;
    case ConditionOp::Less:
        if (param->type == ParamType::Int) {
            return static_cast<float>(param->intValue) < cond.threshold;
        }
        return param->floatValue < cond.threshold;
    case ConditionOp::Equal:
        if (param->type == ParamType::Int) {
            return param->intValue == static_cast<int>(cond.threshold);
        }
        return std::abs(param->floatValue - cond.threshold) < 1e-4f;
    case ConditionOp::NotEqual:
        if (param->type == ParamType::Int) {
            return param->intValue != static_cast<int>(cond.threshold);
        }
        return std::abs(param->floatValue - cond.threshold) >= 1e-4f;
    case ConditionOp::True:
        return param->boolValue;
    case ConditionOp::False:
        return !param->boolValue;
    }
    return false;
}

/// @brief exitTime と全条件の AND で遷移可否を決める。
/// @return 条件が空なら hasExitTime の値 (exitTime なし・条件なしは無効定義として遷移しない)。
bool EvaluateTransition(const AnimationTransition& tr,
                        AnimatorComponent& animator,
                        float normalizedTime)
{
    if (tr.hasExitTime && normalizedTime < tr.exitTime) {
        return false;
    }

    if (tr.conditions.empty()) {
        return tr.hasExitTime;
    }

    for (const auto& cond : tr.conditions) {
        const AnimatorParameter* param = FindParam(animator, cond.paramName);
        if (!CheckCondition(cond, param)) {
            return false;
        }
    }
    return true;
}

/// @brief 遷移に使われた Trigger を false に戻す (Trigger は遷移に消費される発火信号)。
void ConsumeTriggers(AnimatorComponent& animator, const AnimationTransition& tr)
{
    for (const auto& cond : tr.conditions) {
        auto* param = FindParam(animator, cond.paramName);
        if (param && param->type == ParamType::Trigger) {
            param->boolValue = false;
        }
    }
}

StateMachineScope BaseScope(AnimatorComponent& animator)
{
    return StateMachineScope{
        animator.states, animator.anyStateTransitions, animator.defaultStateName,
        animator.currentStateName, animator.stateTime, animator.blendToState,
        animator.blendToTime, animator.blendWeight, animator.blendDuration
    };
}

const AnimationTransition* FindEligibleTransition(
    AnimatorComponent& animator, const std::vector<AnimationState>& states,
    const AnimationState& source, const std::vector<AnimationTransition>& transitions,
    float normalizedTime, bool interruption = false)
{
    for (const auto& tr : transitions) {
        if (interruption && !tr.interruptActiveBlend) {
            continue;
        }
        if (tr.toStateName.empty()) {
            continue;
        }
        // 自己遷移は開始しない。継続条件で毎フレーム成立すると再生時刻が 0 へ戻り続ける。
        if (tr.toStateName == source.name) {
            continue;
        }
        if (FindState(states, tr.toStateName) && EvaluateTransition(tr, animator, normalizedTime)) {
            return &tr;
        }
    }
    return nullptr;
}

void StartTransition(AnimatorComponent& animator, StateMachineScope scope,
                     const AnimationTransition& transition, float sourceDuration)
{
    scope.blendToState = transition.toStateName;
    scope.blendToTime = 0.0f;
    scope.blendWeight = 0.0f;
    if (auto* target = FindState(scope.states, transition.toStateName)) {
        target->blendTree1D.normalizedPhase = 0.0f;
        target->blendTree1D.normalizedPhaseInitialized = false;
        target->blendTree2D.normalizedPhase = 0.0f;
        target->blendTree2D.normalizedPhaseInitialized = false;
    }
    // 正規化指定は遷移元ステート長で実秒へ換算する。
    scope.blendDuration = (std::max)(0.0f, transition.fixedDuration
        ? transition.transitionDuration : transition.transitionDuration * sourceDuration);
    ConsumeTriggers(animator, transition);
}

bool TryStartTransitionScoped(AnimatorComponent& animator,
                              StateMachineScope scope, const AnimationState& source,
                              const std::vector<AnimationTransition>& transitions,
                              float normalizedTime, float sourceDuration)
{
    const auto* transition = FindEligibleTransition(animator, scope.states, source, transitions, normalizedTime);
    if (!transition) {
        return false;
    }
    StartTransition(animator, scope, *transition, sourceDuration);
    return true;
}

/// @note この経路はベースの骨姿勢を保持する。ルート移動・イベント・プロパティの時計は従来の遷移で扱う。
bool SupportsPoseInterruption(const AnimatorComponent& animator, const AnimationState& state)
{
    if (state.mode != AnimationStateMode::Clip) {
        return false;
    }
    const auto* clip = FindClipForState(animator, state);
    return clip && clip->GetDurationSeconds() > 0.0 && clip->events.empty() &&
           clip->propertyTracks.empty();
}

} // namespace

StateMachineScope LayerScope(AnimationLayer& layer)
{
    return StateMachineScope{
        layer.states, layer.anyStateTransitions, layer.defaultStateName,
        layer.runtime.currentStateName, layer.runtime.stateTime, layer.runtime.blendToState,
        layer.runtime.blendToTime, layer.runtime.blendWeight, layer.runtime.blendDuration
    };
}

/// @brief defaultStateName (無ければ states[0]) で初期化する。currentStateName が設定済みなら何もしない。
void InitStateMachineScoped(StateMachineScope scope)
{
    if (!scope.currentStateName.empty()) {
        return;
    }
    if (scope.states.empty()) {
        return;
    }

    if (!scope.defaultStateName.empty() &&
        FindState(scope.states, scope.defaultStateName)) {
        scope.currentStateName = scope.defaultStateName;
    }
    else {
        scope.currentStateName = scope.states[0].name;
    }

    scope.stateTime    = 0.0f;
    scope.blendToState = "";
    scope.blendWeight  = 0.0f;
}

void InitStateMachine(AnimatorComponent& animator)
{
    InitStateMachineScoped(BaseScope(animator));
}

/// @brief ステートマシンを 1 フレーム進める。クロスフェード中は新たな遷移を評価しない。
void UpdateStateMachineScoped(AnimatorComponent& animator, StateMachineScope scope, float dt)
{
    if (!scope.blendToState.empty()) {
        if (!animator.playing) {
            return;
        }

        scope.blendWeight += dt / (std::max)(scope.blendDuration, 1e-4f);

        // クロスフェード中も遷移元を進める。止めると静止ポーズへフェードする。
        const AnimationState* currentSt =
            FindState(scope.states, scope.currentStateName);
        if (currentSt) {
            const float dur = GetStateDuration(animator, *currentSt);
            if (dur > 0.0f) {
                scope.stateTime += dt * currentSt->speed * animator.speed;
                scope.stateTime = currentSt->loop
                    ? WrapTime(scope.stateTime, dur)
                    : std::clamp(scope.stateTime, 0.0f, dur);
            }
        }

        const AnimationState* nextSt = FindState(scope.states, scope.blendToState);
        if (nextSt) {
            const float dur = GetStateDuration(animator, *nextSt);
            if (dur > 0.0f) {
                scope.blendToTime += dt * nextSt->speed * animator.speed;
                if (nextSt->loop) {
                    scope.blendToTime = WrapTime(scope.blendToTime, dur);
                }
                else {
                    scope.blendToTime = std::clamp(scope.blendToTime, 0.0f, dur);
                }
            }
        }

        if (scope.blendWeight >= 1.0f) {
            scope.currentStateName = scope.blendToState;
            scope.stateTime        = scope.blendToTime;
            scope.blendToState     = "";
            scope.blendWeight      = 0.0f;
        }
        return;
    }

    const AnimationState* curSt = FindState(scope.states, scope.currentStateName);
    if (!curSt) {
        return;
    }

    const float duration = GetStateDuration(animator, *curSt);
    if (duration > 0.0f) {
        if (animator.playing) {
            scope.stateTime += dt * curSt->speed * animator.speed;
            if (curSt->loop) {
                scope.stateTime = WrapTime(scope.stateTime, duration);
            }
            else {
                scope.stateTime = std::clamp(scope.stateTime, 0.0f, duration);
            }
        }
    }

    const float normalizedTime = (duration > 0.0f)
        ? std::clamp(scope.stateTime / duration, 0.0f, 1.0f)
        : 0.0f;

    // 通常遷移を優先し、成立しなかったときだけ AnyState を評価する。
    if (!TryStartTransitionScoped(animator, scope, *curSt, curSt->transitions, normalizedTime, duration)) {
        TryStartTransitionScoped(animator, scope, *curSt, scope.anyStateTransitions, normalizedTime, duration);
    }
}

void UpdateStateMachine(AnimatorComponent& animator, float dt)
{
    UpdateStateMachineScoped(animator, BaseScope(animator), dt);
}

void AppendBlendedClips(std::vector<WeightedClip>& source, std::vector<WeightedClip>& target,
                        float targetWeight)
{
    for (auto& clip : source) {
        clip.weight *= 1.0f - targetWeight;
    }
    for (auto& clip : target) {
        clip.weight *= targetWeight;
    }
    source.insert(source.end(), target.begin(), target.end());
}

bool TryInterruptPoseBlend(AnimatorComponent& animator, const asset::Skeleton& skeleton)
{
    if (!animator.playing || animator.blendToState.empty() || animator.externalPose ||
        animator.rootMotion.Extracts() || skeleton.nodes.empty()) {
        return false;
    }

    const auto* activeTarget = FindState(animator.states, animator.blendToState);
    if (!activeTarget) {
        return false;
    }
    const float duration = GetStateDuration(animator, *activeTarget);
    const float normalizedTime = duration > 0.0f
        ? std::clamp(animator.blendToTime / duration, 0.0f, 1.0f) : 0.0f;
    const auto* transition = FindEligibleTransition(animator, animator.states, *activeTarget,
        activeTarget->transitions, normalizedTime, true);
    if (!transition) transition = FindEligibleTransition(animator, animator.states, *activeTarget,
        animator.anyStateTransitions, normalizedTime, true);
    if (!transition) {
        return false;
    }

    const auto* source = FindState(animator.states, animator.currentStateName);
    const auto* target = FindState(animator.states, transition->toStateName);
    if (!source || !target || !SupportsPoseInterruption(animator, *source) ||
        !SupportsPoseInterruption(animator, *activeTarget) || !SupportsPoseInterruption(animator, *target)) {
        return false;
    }

    auto& snapshot = animator.interruptedPose;
    const float targetWeight = std::clamp(animator.blendWeight, 0.0f, 1.0f);
    auto clips = BuildStateClips(animator, *activeTarget, animator.blendToTime);
    if (snapshot.nodes.empty()) {
        auto sourceClips = BuildStateClips(animator, *source, animator.stateTime);
        AppendBlendedClips(sourceClips, clips, targetWeight);
        clips = std::move(sourceClips);
    }
    // 各ノードは自身の旧姿勢だけを読むので、連続割り込みでも同じ保存領域へ書き戻せる。
    BlendedLocalPoseWorkspace localPoses(skeleton, clips, snapshot.nodes, targetWeight);
    snapshot.nodes.resize(skeleton.nodes.size());
    for (size_t i = 0; i < skeleton.nodes.size(); ++i) {
        snapshot.nodes[i] = localPoses.Sample(i, skeleton.nodes[i], clips);
    }
    snapshot.skeleton = &skeleton;
    snapshot.clipWeights = animator.currentBlendWeights;
    snapshot.ikWeight = animator.currentIKWeight;

    const float previousSourceTime = animator.stateTime;
    animator.currentStateName = activeTarget->name;
    animator.stateTime = animator.blendToTime;
    StartTransition(animator, BaseScope(animator), *transition, duration);
    if (target == source) {
        animator.blendToTime = previousSourceTime;
    }
    return true;
}

} // namespace animator_system_detail
} // namespace fbzz::scene
