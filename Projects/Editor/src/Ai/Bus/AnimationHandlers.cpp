/// @file    AnimationHandlers.cpp
/// @brief   Animator の照会 (animation.state / graph / blendTree / pose, avatarMask.get) と、Animator 編集の Operator への口 (animation.* / avatarMask.write)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 編集 (レイヤー・ステートマシン・Slot・再生制御・パラメーター・Avatar Mask) の実体は src/Op/Animation の Operator にだけ置く。ここは payload を Operator の引数へ写す表を持つだけ。
#include "BusInternal.hpp"
#include "OperatorBacked.hpp"

#include "Op/Animation/AnimatorOperatorSupport.hpp"
#include <Editor/Ai/Serialization/OpDataJson.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

using animator_op::AnimatorParamTypeName;
using animator_op::AnimatorParamValueData;

scene::AnimatorComponent* FindAnimator(editor::EditorContext& ctx, const JsonValue& payload, OpResult& error)
{
    if (ctx.activeScene == nullptr) {
        error = OpResult::Err("NO_SCENE", "アクティブシーンがありません");
        return nullptr;
    }
    const std::string id = StringField(payload, "id");
    GameObject* go = ctx.activeScene->FindByGuid(id);
    if (go == nullptr) {
        error = OpResult::Err("NODE_NOT_FOUND", "NodeId が見つかりません: " + id);
        return nullptr;
    }
    scene::AnimatorComponent* animator = go->GetComponent<scene::AnimatorComponent>();
    if (animator == nullptr) {
        error = OpResult::Err("NOT_PRESENT", "AnimatorComponent が装着されていません");
    }
    return animator;
}

OpResult DoAnimationState(editor::EditorContext& ctx, const JsonValue& payload)
{
    OpResult error;
    scene::AnimatorComponent* animator = FindAnimator(ctx, payload, error);
    if (animator == nullptr) {
        return error;
    }
    return OpResult::Data(animator_op::BuildAnimatorStateData(*animator));
}

/// @brief AnimatorSystem が直近フレームに評価したノード行列を、Skeleton の名前と親子情報付きで返す。
OpResult DoAnimationPose(editor::EditorContext& ctx, const JsonValue& payload)
{
    OpResult error;
    scene::AnimatorComponent* animator = FindAnimator(ctx, payload, error);
    if (animator == nullptr) {
        return error;
    }
    const std::string id = StringField(payload, "id");
    GameObject* go = ctx.activeScene->FindByGuid(id);
    scene::SkinnedMeshRenderer* renderer = go->GetComponent<scene::SkinnedMeshRenderer>();
    if (renderer == nullptr) {
        for (int index = 0; index < go->GetChildCount(); ++index) {
            GameObject* child = go->GetChild(index);
            if (child != nullptr && (renderer = child->GetComponent<scene::SkinnedMeshRenderer>()) != nullptr) {
                break;
            }
        }
    }
    if (renderer == nullptr || renderer->model == nullptr || renderer->model->skeleton == nullptr) {
        return OpResult::Err("SKELETON_NOT_READY", "SkinnedMeshRenderer の Skeleton がまだロードされていません");
    }
    const asset::Skeleton& skeleton = *renderer->model->skeleton;
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 128, 1, 512);
    const size_t available = std::min(skeleton.nodes.size(), animator->nodeGlobalTransforms.size());
    JsonValue nodes = JsonValue::MakeArray();
    for (size_t index = 0; index < available && static_cast<int>(index) < limit; ++index) {
        const asset::SkeletonNode& skeletonNode = skeleton.nodes[index];
        JsonValue node = JsonValue::MakeObject();
        node.Set("index", JsonValue(static_cast<int>(index)));
        node.Set("name", JsonValue(skeletonNode.name));
        node.Set("parentIndex", JsonValue(skeletonNode.parentIndex));
        node.Set("boneIndex", JsonValue(skeletonNode.boneIndex));
        node.Set("globalMatrix", MatrixToJson(animator->nodeGlobalTransforms[index]));
        nodes.Push(std::move(node));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(id));
    result.Set("evaluated", JsonValue(!animator->nodeGlobalTransforms.empty()));
    result.Set("nodes", std::move(nodes));
    result.Set("count", JsonValue(static_cast<int>(std::min(available, static_cast<size_t>(limit)))));
    result.Set("total", JsonValue(static_cast<int>(available)));
    result.Set("truncated", JsonValue(available > static_cast<size_t>(limit)));
    return OkJson(std::move(result));
}

/// @name Animator ステートマシン照会・パラメーター駆動
/// @note animation.state は再生状態、animation.pose は骨行列だけで、どのパラメーターがどの遷移を発火させるかという構造は読めない。

JsonValue TransitionToJson(const scene::AnimationTransition& transition)
{
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("toState", JsonValue(transition.toStateName));
    entry.Set("hasExitTime", JsonValue(transition.hasExitTime));
    entry.Set("exitTime", JsonValue(transition.exitTime));
    entry.Set("fixedDuration", JsonValue(transition.fixedDuration));
    entry.Set("transitionDuration", JsonValue(transition.transitionDuration));
    entry.Set("interruptActiveBlend", JsonValue(transition.interruptActiveBlend));
    JsonValue conditions = JsonValue::MakeArray();
    for (const auto& condition : transition.conditions) {
        JsonValue conditionJson = JsonValue::MakeObject();
        conditionJson.Set("parameter", JsonValue(condition.paramName));
        conditionJson.Set("op", JsonValue(scene::CONDITION_OP_TABLE.ToCString(condition.op, "unknown")));
        conditionJson.Set("threshold", JsonValue(condition.threshold));
        conditions.Push(std::move(conditionJson));
    }
    entry.Set("conditions", std::move(conditions));
    return entry;
}

/// @brief レイヤー 1 件を要約 JSON へ変換する (マスク・加算設定・ステート数・実行中ステートを含む)。
/// @note 書けるが読めない状態だと、作った構成を確認できず重複作成を繰り返すことになる。
JsonValue AnimationLayerToJson(const scene::AnimationLayer& layer)
{
    JsonValue entry = JsonValue::MakeObject();
    entry.Set("name", JsonValue(layer.name));
    entry.Set("enabled", JsonValue(layer.enabled));
    entry.Set("weight", JsonValue(layer.weight));
    entry.Set("mode", JsonValue(std::string(
        layer.mode == scene::AnimationLayerMode::Additive ? "additive" : "override")));
    entry.Set("maskPath", JsonValue(layer.mask.path));
    entry.Set("maskLoaded", JsonValue(layer.mask.loaded));

    // 独自ステートマシンの有無で、どちらの再生方式かが決まる。
    entry.Set("hasOwnStateMachine", JsonValue(!layer.states.empty()));
    entry.Set("stateCount", JsonValue(static_cast<int>(layer.states.size())));
    entry.Set("defaultState", JsonValue(layer.defaultStateName));
    entry.Set("currentState", JsonValue(
        layer.states.empty() ? std::string{} : layer.runtime.currentStateName));
    entry.Set("blendToState", JsonValue(layer.runtime.blendToState));

    if (layer.mode == scene::AnimationLayerMode::Additive) {
        JsonValue additive = JsonValue::MakeObject();
        additive.Set("sourcePath", JsonValue(layer.additiveReference.sourcePath));
        additive.Set("clipName", JsonValue(layer.additiveReference.clipName));
        additive.Set("time", JsonValue(layer.additiveReference.time));
        entry.Set("additiveReference", std::move(additive));
    }

    JsonValue slot = JsonValue::MakeObject();
    slot.Set("active", JsonValue(layer.slot.active));
    slot.Set("stopping", JsonValue(layer.slot.stopping));
    slot.Set("weight", JsonValue(layer.slot.weight));
    slot.Set("clipName", JsonValue(layer.slot.clipName));
    slot.Set("sourcePath", JsonValue(layer.slot.sourcePath));
    entry.Set("slot", std::move(slot));
    return entry;
}

/// @name Avatar Mask (.mask)
/// @note レイヤーに maskPath を割り当てられても、マスク自体を作れなければ MCP から上半身/下半身の出し分けを完結できない。アセット単位で読み書きする。

OpResult DoAvatarMaskGet(editor::EditorContext& ctx, const JsonValue& payload)
{
    const std::string path = StringField(payload, "path");
    std::string absPath;
    OpResult error;
    if (!animator_op::ResolveAvatarMaskPath(ctx, path, absPath, error)) {
        return error;
    }
    asset::AvatarMaskAsset mask;
    if (!asset::LoadAvatarMaskAsset(absPath, mask)) {
        return OpResult::Err("NOT_FOUND", "マスクを読み込めません: " + absPath);
    }
    return OpResult::Data(animator_op::AvatarMaskData(mask, path));
}

/// @brief AnimatorComponent のステートマシン全体 (states / transitions / parameters / anyState) を、現在の再生ステートやパラメーターのライブ値付きで返す。
OpResult DoAnimationGraph(editor::EditorContext& ctx, const JsonValue& payload)
{
    OpResult error;
    scene::AnimatorComponent* animator = FindAnimator(ctx, payload, error);
    if (animator == nullptr) {
        return error;
    }

    // layer 指定があれば、そのレイヤーの独自ステートマシンを返す。省略で Base Layer。
    const std::string layerName = StringField(payload, "layer");
    const scene::AnimationLayer* targetLayer = nullptr;
    if (!layerName.empty()) {
        targetLayer = animator->FindLayer(layerName);
        if (targetLayer == nullptr) {
            return OpResult::Err("LAYER_NOT_FOUND", "レイヤーが見つかりません: " + layerName);
        }
    }

    const std::vector<scene::AnimationState>& targetStates =
        targetLayer ? targetLayer->states : animator->states;
    const std::vector<scene::AnimationTransition>& targetAnyState =
        targetLayer ? targetLayer->anyStateTransitions : animator->anyStateTransitions;
    const std::string& targetDefaultName =
        targetLayer ? targetLayer->defaultStateName : animator->defaultStateName;
    const std::string& targetCurrentName =
        targetLayer ? targetLayer->runtime.currentStateName : animator->currentStateName;

    JsonValue parameters = JsonValue::MakeArray();
    for (const auto& param : animator->parameters) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("name", JsonValue(param.name));
        entry.Set("type", JsonValue(AnimatorParamTypeName(param.type)));
        entry.Set("value", OpDataToJson(AnimatorParamValueData(param)));
        parameters.Push(std::move(entry));
    }

    // 実効デフォルトステート名 (未指定時は先頭)。Entry リンクの解決規則と一致させる。
    std::string defaultState = targetDefaultName;
    if (defaultState.empty() && !targetStates.empty()) {
        defaultState = targetStates.front().name;
    }

    JsonValue states = JsonValue::MakeArray();
    for (const auto& state : targetStates) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("name", JsonValue(state.name));
        entry.Set("mode", JsonValue(scene::ANIMATION_STATE_MODE_TABLE.ToCString(state.mode, "unknown")));
        entry.Set("clipName", JsonValue(state.clipName));
        entry.Set("sourcePath", JsonValue(state.sourcePath));
        entry.Set("speed", JsonValue(state.speed));
        entry.Set("loop", JsonValue(state.loop));
        entry.Set("ikWeight", JsonValue(state.ikWeight));
        entry.Set("isDefault", JsonValue(state.name == defaultState));
        entry.Set("isCurrent", JsonValue(state.name == targetCurrentName));
        // BlendTree は駆動パラメーターとモーション数を要約表示する。
        if (state.mode == scene::AnimationStateMode::BlendTree1D) {
            entry.Set("blendParameter", JsonValue(state.blendTree1D.paramName));
            entry.Set("motionCount", JsonValue(static_cast<int>(state.blendTree1D.motions.size())));
        } else if (state.mode == scene::AnimationStateMode::BlendTree2D) {
            entry.Set("blendParameterX", JsonValue(state.blendTree2D.paramX));
            entry.Set("blendParameterY", JsonValue(state.blendTree2D.paramY));
            entry.Set("motionCount", JsonValue(static_cast<int>(state.blendTree2D.motions.size())));
        }
        JsonValue transitions = JsonValue::MakeArray();
        for (const auto& transition : state.transitions) {
            transitions.Push(TransitionToJson(transition));
        }
        entry.Set("transitions", std::move(transitions));
        states.Push(std::move(entry));
    }

    JsonValue anyStateTransitions = JsonValue::MakeArray();
    for (const auto& transition : targetAnyState) {
        anyStateTransitions.Push(TransitionToJson(transition));
    }

    // layers はどのグラフを見ているかに関わらず常に返す。Base Layer を見に来て他レイヤーの存在を見落とすことを 1 回の問い合わせで防ぐ。
    JsonValue layers = JsonValue::MakeArray();
    for (const auto& layer : animator->layers) {
        layers.Push(AnimationLayerToJson(layer));
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(StringField(payload, "id")));
    result.Set("controllerPath", JsonValue(animator->controllerPath));
    // どのグラフを返したか。空なら Base Layer。
    result.Set("layer", JsonValue(layerName));
    result.Set("defaultState", JsonValue(defaultState));
    result.Set("currentState", JsonValue(targetCurrentName));
    result.Set("blendToState", JsonValue(
        targetLayer ? targetLayer->runtime.blendToState : animator->blendToState));
    result.Set("blendWeight", JsonValue(
        targetLayer ? targetLayer->runtime.blendWeight : animator->blendWeight));
    result.Set("baseLayerMaskPath", JsonValue(animator->baseLayerMask.path));
    result.Set("parameters", std::move(parameters));
    result.Set("states", std::move(states));
    result.Set("anyStateTransitions", std::move(anyStateTransitions));
    result.Set("layers", std::move(layers));
    return OkJson(std::move(result));
}

/// @brief 指定ステートの BlendTree 構成を掘り下げて返す。
/// @note animation.graph はモーション数の要約に留めるが、こちらは各 Motion の source/clip/座標/speed/IK と直近フレームのランタイム Weight まで含める。
OpResult DoAnimationBlendTree(editor::EditorContext& ctx, const JsonValue& payload)
{
    OpResult error;
    scene::AnimatorComponent* animator = FindAnimator(ctx, payload, error);
    if (animator == nullptr) {
        return error;
    }

    const std::string stateName = StringField(payload, "state");
    if (stateName.empty()) {
        return OpResult::Err("BAD_ARG", "state 名が必要です");
    }

    const scene::AnimationState* state = nullptr;
    for (const auto& candidate : animator->states)
        if (candidate.name == stateName) {
            state = &candidate;
            break;
        }
    if (state == nullptr) {
        return OpResult::Err("STATE_NOT_FOUND", "Animator state が見つかりません: " + stateName);
    }
    if (state->mode == scene::AnimationStateMode::Clip) {
        return OpResult::Err("NOT_BLEND_TREE", "このステートは BlendTree ではありません (mode=clip): " + stateName);
    }

    // 直近フレームの clipName→weight を引けるようにする (Motion への逆引き用)。
    auto runtimeWeight = [&](const std::string& clipName) -> const float* {
        for (const auto& entry : animator->currentBlendWeights)
            if (entry.first == clipName) {
                return &entry.second;
            }
        return nullptr;
    };

    auto motionToJson = [&](const scene::BlendTreeMotion& motion, bool is2D) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("sourcePath", JsonValue(motion.sourcePath));
        entry.Set("clipName", JsonValue(motion.clipName));
        entry.Set("clipIndex", JsonValue(motion.clipIndex));
        if (is2D) {
            entry.Set("posX", JsonValue(motion.posX));
            entry.Set("posY", JsonValue(motion.posY));
        } else {
            entry.Set("threshold", JsonValue(motion.threshold));
        }
        entry.Set("speed", JsonValue(motion.speed));
        entry.Set("ikWeight", JsonValue(motion.ikWeight));
        if (const float* weight = runtimeWeight(motion.clipName)) {
            entry.Set("runtimeWeight", JsonValue(*weight));
        }
        return entry;
    };

    JsonValue result = JsonValue::MakeObject();
    result.Set("id", JsonValue(StringField(payload, "id")));
    result.Set("state", JsonValue(stateName));
    result.Set("mode", JsonValue(scene::ANIMATION_STATE_MODE_TABLE.ToCString(state->mode, "unknown")));
    result.Set("isCurrent", JsonValue(stateName == animator->currentStateName));

    JsonValue motions = JsonValue::MakeArray();
    if (state->mode == scene::AnimationStateMode::BlendTree1D) {
        const auto& tree = state->blendTree1D;
        result.Set("parameter", JsonValue(tree.paramName));
        result.Set("parameterValue", JsonValue(animator->GetFloat(tree.paramName)));
        result.Set("dampTime", JsonValue(tree.dampTime));
        result.Set("syncNormalizedTime", JsonValue(tree.syncNormalizedTime));
        for (const auto& motion : tree.motions) {
            motions.Push(motionToJson(motion, false));
        }
    } else {
        const auto& tree = state->blendTree2D;
        result.Set("parameterX", JsonValue(tree.paramX));
        result.Set("parameterY", JsonValue(tree.paramY));
        result.Set("parameterValueX", JsonValue(animator->GetFloat(tree.paramX)));
        result.Set("parameterValueY", JsonValue(animator->GetFloat(tree.paramY)));
        result.Set("blendType",
            JsonValue(tree.type == scene::BlendTree2DType::SimpleDirectional
                ? "simpleDirectional" : "freeformCartesian"));
        result.Set("dampTime", JsonValue(tree.dampTime));
        result.Set("syncNormalizedTime", JsonValue(tree.syncNormalizedTime));
        for (const auto& motion : tree.motions) {
            motions.Push(motionToJson(motion, true));
        }
    }
    result.Set("motions", std::move(motions));
    return OkJson(std::move(result));
}

/// @brief payload のキーのうち、Operator が宣言している引数と同名で型の合うものだけを引数へ写す。
/// @note 従来のバスは型が合わないキーを無視していた (例: speed に文字列を渡すと指定なし扱い)。BAD_ARG にせず同じく無視するため、ReadJsonOpArg ではなくここで型の合うキーだけを写す。
void ReadTypedArguments(const EditorOperator& op, const JsonValue& payload, OpArgs& args)
{
    for (const OpParam& param : op.params) {
        const JsonValue* value = payload.Find(param.name.c_str());
        if (param.name == "node" || param.name == "dryRun" || value == nullptr) {
            continue;
        }
        switch (param.type) {
        case OpParamType::String:
            if (value->IsString()) {
                args.Set(param.name, value->AsString());
            }
            break;
        case OpParamType::Bool:
            if (value->IsBool()) {
                args.Set(param.name, value->AsBool());
            }
            break;
        case OpParamType::Int:
            if (value->IsNumber()) {
                args.Set(param.name, value->AsInt());
            }
            break;
        case OpParamType::Float:
            if (value->IsNumber()) {
                args.Set(param.name, static_cast<float>(value->AsNumber()));
            }
            break;
        case OpParamType::Data:
            args.Set(param.name, JsonToOpData(*value));
            break;
        default:
            break;
        }
    }
}

/// @brief payload を Animator 編集の Operator の引数へ写す。対象は id を node として明示させる。
/// @param[out] err 失敗時のエラー。符号は NO_SCENE / NODE_NOT_FOUND。
bool ReadAnimationArguments(const editor::EditorContext& ctx, const EditorOperator& op, const JsonValue& payload,
                            OpArgs& args, OpResult& err)
{
    // バスは対象を必ず明示させる。Operator の「省略すると選択中」をバスから暗黙に使わせない。
    if (ctx.activeScene == nullptr) {
        err = OpResult::Err("NO_SCENE", "アクティブシーンがありません");
        return false;
    }
    const std::string id = StringField(payload, "id");
    if (ctx.activeScene->FindByGuid(id) == nullptr) {
        err = OpResult::Err("NODE_NOT_FOUND", "NodeId が見つかりません: " + id);
        return false;
    }
    args.Set("node", id);
    ReadTypedArguments(op, payload, args);
    return true;
}

/// @brief payload を Avatar Mask の Operator の引数へ写す。対象は GameObject でなく path なので node は無い。
bool ReadAvatarMaskArguments(const editor::EditorContext&, const EditorOperator& op, const JsonValue& payload,
                             OpArgs& args, OpResult&)
{
    ReadTypedArguments(op, payload, args);
    return true;
}

/// @brief Undo 可能な Animator 編集。Operator が未適用の command を返し、適用・dryRun・transaction は Dispatcher が行う。
constexpr OperatorBinding ANIMATION_EDIT_BINDINGS[] = {
    {"animation.addLayer",        "animation.add_layer",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.removeLayer",     "animation.remove_layer",      {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.setLayer",        "animation.set_layer",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.playSlot",        "animation.play_slot",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.stopSlot",        "animation.stop_slot",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.addMotion",       "animation.add_motion",        {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.removeMotion",    "animation.remove_motion",     {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.setMotion",       "animation.set_motion",        {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.addParameter",    "animation.add_parameter",     {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.removeParameter", "animation.remove_parameter",  {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.addState",        "animation.add_state",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.removeState",     "animation.remove_state",      {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.setState",        "animation.set_state",         {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.addTransition",   "animation.add_transition",    {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.removeTransition", "animation.remove_transition", {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.setCondition",    "animation.set_condition",     {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
};

/// @brief Undo に載せない直接実行 (再生制御・パラメーター設定・Avatar Mask のファイル書き込み)。応答は Operator の data。
constexpr OperatorBinding ANIMATION_COMMAND_BINDINGS[] = {
    {"animation.control",         "animation.control",           {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"animation.setParameter",    "animation.set_parameter",     {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAnimationArguments},
    {"avatarMask.write",          "avatar_mask.write",           {}, &RegisterAnimationOperators, nullptr, nullptr, &ReadAvatarMaskArguments},
};

} // namespace

void RegisterAnimationHandlers(BusHandlerTable& table)
{
    table.AddQuery("animation.state", [](BusCall& call) { return DoAnimationState(call.ctx, call.payload); });
    table.AddQuery("animation.graph", [](BusCall& call) { return DoAnimationGraph(call.ctx, call.payload); });
    table.AddQuery("animation.blendTree", [](BusCall& call) { return DoAnimationBlendTree(call.ctx, call.payload); });
    table.AddQuery("animation.pose", [](BusCall& call) { return DoAnimationPose(call.ctx, call.payload); });
    table.AddQuery("avatarMask.get", [](BusCall& call) { return DoAvatarMaskGet(call.ctx, call.payload); });

    AddOperatorBuilders(table, ANIMATION_EDIT_BINDINGS);
    AddOperatorCommands(table, ANIMATION_COMMAND_BINDINGS);
}

} // namespace fbzz::editor::ai::bus
