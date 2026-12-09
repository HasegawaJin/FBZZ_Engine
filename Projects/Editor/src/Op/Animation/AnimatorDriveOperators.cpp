/// @file    AnimatorDriveOperators.cpp
/// @brief   Animator の再生制御 (animation.control) とパラメーター設定 (animation.set_parameter) の Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note どちらもランタイムの状態を直接書き換える Action で、Undo には載せない。Undo 履歴はシーンの編集用で、再生位置やパラメーターの一時値を混ぜると Undo の意味が食い違う。
/// @note 応答は AI バスの契約として固定する。control は animation.state と同じ再生状態、set_parameter は設定後のパラメーター 1 件。
/// @note 引数はすべて required = false で宣言し、必須かどうかは exec が固定の符号で返す。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include "Op/Animation/AnimationOperatorsInternal.hpp"
#include "Op/Animation/AnimatorOperatorSupport.hpp"

#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <algorithm>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

using namespace animator_op;

/// @brief state 引数で指定されたステートへ切り替える。再生位置とブレンドは巻き戻す。
void JumpToState(scene::AnimatorComponent& animator, const std::string& stateName)
{
    animator.currentStateName = stateName;
    animator.stateTime = 0.0f;
    animator.blendToState.clear();
    animator.blendToTime = 0.0f;
    animator.blendWeight = 0.0f;
}

/// @brief frame seek の換算に使う clip を、ステートの参照 (取り込み元 + clip 名 → clip 名 → clipIndex) から探す。
/// @return 見つからなければ nullptr。
const asset::AnimationClip* FindStateClip(const scene::AnimatorComponent& animator, const std::string& stateName)
{
    const auto stateIterator = std::find_if(animator.states.begin(), animator.states.end(), [&](const scene::AnimationState& state) {
        return state.name == stateName;
    });
    if (stateIterator == animator.states.end()) {
        return nullptr;
    }
    const scene::AnimationState& state = *stateIterator;
    if (!state.sourcePath.empty()) {
        for (size_t index = 0; index < animator.ClipCount(); ++index) {
            if (index < animator.clipSourcePaths.size()
                && animator.clipSourcePaths[index] == state.sourcePath
                && (state.clipName.empty() || animator.ClipAt(index).name == state.clipName)) {
                return &animator.ClipAt(index);
            }
        }
    }
    if (!state.clipName.empty()) {
        for (const auto& candidate : animator.Clips()) {
            if (candidate.name == state.clipName) {
                return &candidate;
            }
        }
    }
    if (state.clipIndex >= 0 && state.clipIndex < static_cast<int>(animator.ClipCount())) {
        return &animator.ClipAt(static_cast<size_t>(state.clipIndex));
    }
    return nullptr;
}

OpResult ExecControl(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    OpResult error;
    if (!ResolveAnimatorTarget(context, args, target, error)) {
        return error;
    }
    scene::AnimatorComponent& animator = *target.animator;

    const std::string action    = args.GetString("action");
    const std::string stateName = args.GetString("state");
    const bool hasTime  = args.Has("time");
    const bool hasFrame = args.Has("frame");
    if (action != "play" && action != "pause" && action != "stop" && action != "seek") {
        return OpResult::Err("BAD_ARG", "Unknown animation action: " + action);
    }
    if (action == "seek" && !hasTime && !hasFrame) {
        return OpResult::Err("BAD_ARG", "seek requires time or frame.");
    }
    if (!stateName.empty()) {
        const auto iterator = std::find_if(animator.states.begin(), animator.states.end(), [&](const scene::AnimationState& state) {
            return state.name == stateName;
        });
        if (iterator == animator.states.end()) {
            return OpResult::Err("STATE_NOT_FOUND", "Animator state not found: " + stateName);
        }
    }

    // バスの dryRun。検証だけ行い、状態を変えない。応答はバスの契約 (DryRunPreview("animation.control:" + action)) と同じ。
    if (args.GetBool("dryRun")) {
        return DryRunResult("animation.control:" + action);
    }

    // 書き込みの前に、失敗し得る換算 (frame → 秒) を済ませる。失敗したときに state だけ切り替わった状態を残さない。
    float seekSeconds = hasTime ? args.GetFloat("time") : -1.0f;
    if (action == "seek" && hasFrame) {
        const asset::AnimationClip* clip = FindStateClip(animator, stateName.empty() ? animator.currentStateName : stateName);
        if (clip == nullptr || clip->frameRate <= 0.0f) {
            return OpResult::Err("CLIP_NOT_READY", "frame seek requires a loaded clip.");
        }
        seekSeconds = args.GetFloat("frame") / clip->frameRate;
    }
    if (action == "seek" && seekSeconds < 0.0f) {
        return OpResult::Err("BAD_ARG", "seek requires time or frame.");
    }

    if (!stateName.empty()) {
        JumpToState(animator, stateName);
    }
    if (action == "play") {
        animator.playing = true;
    } else if (action == "pause") {
        animator.playing = false;
    } else if (action == "stop") {
        animator.playing = false;
        animator.stateTime = 0.0f;
    } else {
        animator.stateTime = seekSeconds;
    }
    return OpResult::Data(BuildAnimatorStateData(animator));
}

OpResult ExecSetParameter(OpContext& context, const OpArgs& args)
{
    AnimatorTarget target;
    OpResult error;
    if (!ResolveAnimatorTarget(context, args, target, error)) {
        return error;
    }
    scene::AnimatorComponent& animator = *target.animator;

    const std::string name = args.GetString("name");
    if (name.empty()) {
        return OpResult::Err("BAD_ARG", "Parameter name is required.");
    }
    scene::AnimatorParameter* param = nullptr;
    for (auto& candidate : animator.parameters)
        if (candidate.name == name) {
            param = &candidate;
            break;
        }
    if (param == nullptr) {
        return OpResult::Err("PARAM_NOT_FOUND", "Animator parameter not found: " + name);
    }

    const OpData* value = args.GetData("value");

    // 型ごとの入力検証。Trigger だけは value 省略で「発火」を許可する。
    double number = 0.0;
    switch (param->type) {
    case scene::ParamType::Float:
    case scene::ParamType::Int:
        if (value == nullptr || !ReadDataNumber(*value, number)) {
            return OpResult::Err("BAD_ARG", "A numeric value is required (" + std::string(AnimatorParamTypeName(param->type)) + ")");
        }
        break;
    case scene::ParamType::Bool:
        if (value == nullptr || !value->IsBool()) {
            return OpResult::Err("BAD_ARG", "A boolean value is required (bool).");
        }
        break;
    case scene::ParamType::Trigger:
        // 省略 = 発火 (true)。明示指定は bool のみ許可する (false でリセット可能)。
        if (value != nullptr && !value->IsBool()) {
            return OpResult::Err("BAD_ARG", "value for a trigger can only be a boolean.");
        }
        break;
    }

    // バスの dryRun。検証だけ行い、状態を変えない。応答はバスの契約 (DryRunPreview("animation.setParameter:" + name)) と同じ。
    if (args.GetBool("dryRun")) {
        return DryRunResult("animation.setParameter:" + name);
    }

    switch (param->type) {
    case scene::ParamType::Float:
        param->floatValue = static_cast<float>(number);
        break;
    case scene::ParamType::Int:
        param->intValue = value->IsInt() ? value->AsInt() : static_cast<int>(number);
        break;
    case scene::ParamType::Bool:
        param->boolValue = value->AsBool();
        break;
    case scene::ParamType::Trigger:
        param->boolValue = (value == nullptr) ? true : value->AsBool();
        break;
    }

    OpData result = OpData::MakeObject();
    result.Set("id", OpData(target.instanceId));
    result.Set("name", OpData(param->name));
    result.Set("type", OpData(AnimatorParamTypeName(param->type)));
    result.Set("value", AnimatorParamValueData(*param));
    return OpResult::Data(std::move(result));
}

} // namespace

void RegisterAnimatorDriveOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op;
        op.id       = "animation.control";
        op.label    = "Control Animator";
        op.category = "Animation";
        op.desc     = "Plays, pauses, stops or seeks an Animator and returns the playback state after the operation. If state is given, switches to that state.";
        op.caution  = "Directly overwrites the playback position and state. Not recorded in Undo.";
        op.kind     = OpKind::Action;
        op.params   = {
            NodeParam(),
            MakeParam("action", OpParamType::String, "play / pause / stop / seek (required)"),
            MakeParam("state", OpParamType::String, "Name of the state to switch to. If omitted, the current state is kept"),
            MakeParam("time", OpParamType::Float, "Seconds for seek"),
            MakeParam("frame", OpParamType::Float, "Frame number for seek. Takes precedence over time"),
            DryRunParam(),
        };
        op.exec = ExecControl;
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id       = "animation.set_parameter";
        op.label    = "Set Animator Parameter";
        op.category = "Animation";
        op.desc     = "Sets the current value of an Animator parameter by name. AnimatorSystem applies it to transitions and BlendTrees on the next frame.";
        op.caution  = "Directly overwrites the runtime value. Not recorded in Undo.";
        op.kind     = OpKind::Action;
        op.params   = {
            NodeParam(),
            MakeParam("name", OpParamType::String, "Parameter name (required)"),
            MakeParam("value", OpParamType::Data, "Value matching the declared type. Only for a trigger, omitting it fires it"),
            DryRunParam(),
        };
        op.exec = ExecSetParameter;
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
