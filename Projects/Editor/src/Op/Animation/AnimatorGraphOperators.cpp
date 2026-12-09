/// @file    AnimatorGraphOperators.cpp
/// @brief   Animator ステートマシン (パラメーター・ステート・BlendTree Motion・遷移・条件) を編集する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの animation.addParameter などの編集の実体は、型ごとに分けたこの Operator が持つ。バスは引数を読んでここを呼ぶだけ。
/// @note 検証の順序と符号 (NODE_NOT_FOUND → NOT_PRESENT → LAYER_NOT_FOUND → 型ごとの BAD_ARG ...) は AI バスの応答の契約として固定する。引数はすべて required = false で宣言し、必須かどうかは exec が固定の符号で返す。
/// @note どれも適用前の command を返す (deferredApply)。バスの transaction が複数の編集を 1 つの履歴へ束ねるため、適用は呼び出し側が行う。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include "Op/Animation/AnimationOperatorsInternal.hpp"
#include "Op/Animation/AnimatorOperatorSupport.hpp"

#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>

#include <algorithm>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor {

namespace {

using namespace animator_op;

/// @brief 編集対象の Animator と、編集するグラフ (Base Layer か指定レイヤー)。
struct GraphEdit {
    AnimatorTarget target;    ///< 対象の Animator。
    std::string    layerName; ///< layer 引数。空なら Base Layer。
    GraphView      graph;     ///< layerName が指すグラフ。
};

/// @brief 型ごとの検証と command の組み立て。
using GraphBuilder = OpResult (*)(const OpContext& context, const OpArgs& args, GraphEdit& edit);

/// @brief Animator とグラフを解決する。全 11 型が最初に通る共通の前半。
/// @param[out] error 失敗時のエラー。符号は NO_SCENE / NODE_NOT_FOUND / NOT_PRESENT / LAYER_NOT_FOUND。
bool ResolveGraphEdit(const OpContext& context, const OpArgs& args, GraphEdit& edit, OpResult& error)
{
    if (!ResolveAnimatorTarget(context, args, edit.target, error)) {
        return false;
    }
    // レイヤー指定 (省略で Base Layer)。上半身レイヤー等に独自の遷移グラフを組めるよう、編集がどのグラフに対するものかを選べるようにする。
    edit.layerName = args.GetString("layer");
    if (!FindGraph(*edit.target.animator, edit.layerName, edit.graph)) {
        error = OpResult::Err("LAYER_NOT_FOUND", "Layer not found: " + edit.layerName);
        return false;
    }
    return true;
}

/// @brief 共通の宣言 (node / layer 引数) と、解決後に builder を呼ぶ exec を持つ Operator を作る。
EditorOperator MakeGraphOperator(const char* id, const char* label, const char* desc, const char* undoLabel,
                                 std::vector<OpParam> params, GraphBuilder build)
{
    EditorOperator op = MakeDeferredMutation(id, label, desc, undoLabel);
    op.params = { NodeParam(), MakeParam("layer", OpParamType::String, "Name of the layer to edit. Defaults to Base Layer") };
    op.params.insert(op.params.end(), std::make_move_iterator(params.begin()), std::make_move_iterator(params.end()));
    op.exec = [build](OpContext& context, const OpArgs& args) -> OpResult {
        GraphEdit edit;
        OpResult error;
        if (!ResolveGraphEdit(context, args, edit, error)) {
            return error;
        }
        return build(context, args, edit);
    };
    return op;
}

/// @name 名前から値への変換
/// @{

/// @brief CONDITION_OP_TABLE の保存名から ConditionOp を引く。未知文字列は false を返す。
bool ParseConditionOp(const std::string& name, scene::ConditionOp& out)
{
    const std::optional<scene::ConditionOp> parsed = scene::CONDITION_OP_TABLE.FromString(name);
    if (!parsed.has_value()) {
        return false;
    }
    out = *parsed;
    return true;
}

/// @brief Bool/Trigger 用 (True/False) は閾値を使わない。それ以外 (Float/Int 比較) は threshold が有効。
bool ConditionOpUsesThreshold(scene::ConditionOp op)
{
    return op != scene::ConditionOp::True && op != scene::ConditionOp::False;
}

/// @brief ANIMATION_STATE_MODE_TABLE の保存名から AnimationStateMode を引く。未知文字列は false。
bool ParseAnimationStateMode(const std::string& name, scene::AnimationStateMode& out)
{
    const std::optional<scene::AnimationStateMode> parsed = scene::ANIMATION_STATE_MODE_TABLE.FromString(name);
    if (!parsed.has_value()) {
        return false;
    }
    out = *parsed;
    return true;
}

/// @brief BlendTree2D の座標解釈方式を文字列から解く。未知文字列は false。
bool ParseBlendTree2DType(const std::string& name, scene::BlendTree2DType& out)
{
    if (name == "simpleDirectional") {
        out = scene::BlendTree2DType::SimpleDirectional;
        return true;
    }
    if (name == "freeformCartesian") {
        out = scene::BlendTree2DType::FreeformCartesian;
        return true;
    }
    return false;
}
/// @}

/// @brief 指定ステートを新名にリネームし、全遷移参照・defaultState・ランタイムステート名を追従させる。
void RenameAnimatorState(scene::AnimatorComponent& animator, const std::string& oldName, const std::string& newName)
{
    for (auto& state : animator.states) {
        if (state.name == oldName) {
            state.name = newName;
        }
        for (auto& transition : state.transitions)
            if (transition.toStateName == oldName) {
                transition.toStateName = newName;
            }
    }
    for (auto& transition : animator.anyStateTransitions)
        if (transition.toStateName == oldName) {
            transition.toStateName = newName;
        }
    if (animator.defaultStateName == oldName) {
        animator.defaultStateName = newName;
    }
    if (animator.currentStateName == oldName) {
        animator.currentStateName = newName;
    }
    if (animator.blendToState == oldName) {
        animator.blendToState = newName;
    }
}

/// @name パラメーター
/// @{

OpResult BuildAddParameter(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    const std::string name = args.GetString("name");
    if (name.empty()) {
        return OpResult::Err("BAD_ARG", "Parameter name is required.");
    }
    const scene::AnimatorComponent& animator = *edit.target.animator;
    const bool duplicate = std::any_of(animator.parameters.begin(), animator.parameters.end(),
        [&](const scene::AnimatorParameter& p) { return p.name == name; });
    if (duplicate) {
        return OpResult::Err("DUPLICATE_PARAM", "A parameter with the same name already exists: " + name);
    }

    scene::AnimatorParameter prototype;
    prototype.name = name;
    // type 省略時は float。value 省略時は型ごとの既定 (0 / false)。
    const std::string typeName = args.GetString("type");
    if (!typeName.empty()) {
        if (typeName == "float") {
            prototype.type = scene::ParamType::Float;
        } else if (typeName == "int") {
            prototype.type = scene::ParamType::Int;
        } else if (typeName == "bool") {
            prototype.type = scene::ParamType::Bool;
        } else if (typeName == "trigger") {
            prototype.type = scene::ParamType::Trigger;
        } else {
            return OpResult::Err("BAD_ARG", "type must be one of float/int/bool/trigger.");
        }
    }
    if (const OpData* value = args.GetData("value"); value != nullptr) {
        double number = 0.0;
        switch (prototype.type) {
        case scene::ParamType::Float:
            if (!ReadDataNumber(*value, number)) {
                return OpResult::Err("BAD_ARG", "value for float must be a number.");
            }
            prototype.floatValue = static_cast<float>(number);
            break;
        case scene::ParamType::Int:
            if (!ReadDataNumber(*value, number)) {
                return OpResult::Err("BAD_ARG", "value for int must be a number.");
            }
            prototype.intValue = value->IsInt() ? value->AsInt() : static_cast<int>(number);
            break;
        case scene::ParamType::Bool:
        case scene::ParamType::Trigger:
            if (!value->IsBool()) {
                return OpResult::Err("BAD_ARG", "value for bool/trigger must be a boolean.");
            }
            prototype.boolValue = value->AsBool();
            break;
        }
    }
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Add Animator Parameter"),
        [prototype](scene::AnimatorComponent& a) { a.parameters.push_back(prototype); }));
}

OpResult BuildRemoveParameter(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    const std::string name = args.GetString("name");
    if (name.empty()) {
        return OpResult::Err("BAD_ARG", "Parameter name is required.");
    }
    const scene::AnimatorComponent& animator = *edit.target.animator;
    const bool exists = std::any_of(animator.parameters.begin(), animator.parameters.end(),
        [&](const scene::AnimatorParameter& p) { return p.name == name; });
    if (!exists) {
        return OpResult::Err("PARAM_NOT_FOUND", "Parameter not found: " + name);
    }
    // このパラメーターを参照する遷移条件は残す。無効参照は発火しないだけで壊れず、Undo で丸ごと戻せるため cascade 削除しない。
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Remove Animator Parameter"),
        [name](scene::AnimatorComponent& a) {
            a.parameters.erase(
                std::remove_if(a.parameters.begin(), a.parameters.end(),
                    [&](const scene::AnimatorParameter& p) { return p.name == name; }),
                a.parameters.end());
        }));
}
/// @}

/// @name ステート
/// @{

/// @brief add_state と set_state が共有する、ステートの部分指定。指定されたキーだけを書き換える。
struct StateFields {
    std::optional<std::string> sourcePath; ///< 状態の元のアセットのパス。未指定なら変更しない。
    std::optional<std::string> clipName; ///< クリップ名。未指定なら変更しない。
    std::optional<int>         clipIndex; ///< クリップの番号。未指定なら変更しない。
    std::optional<float>       speed; ///< 再生速度。未指定なら変更しない。
    std::optional<bool>        loop; ///< ループするか。未指定なら変更しない。
    std::optional<float>       ikWeight; ///< IK の重み。未指定なら変更しない。
    std::optional<std::string> blendParameter; ///< ブレンドパラメーター名。未指定なら変更しない。
    std::optional<std::string> blendParameterX; ///< 2D ブレンドの X 軸のパラメーター名。未指定なら変更しない。
    std::optional<std::string> blendParameterY; ///< 2D ブレンドの Y 軸のパラメーター名。未指定なら変更しない。
};

StateFields ReadStateFields(const OpArgs& args)
{
    StateFields fields;
    fields.sourcePath      = ArgString(args, "sourcePath");
    fields.clipName        = ArgString(args, "clipName");
    fields.clipIndex       = ArgInt(args, "clipIndex");
    fields.speed           = ArgFloat(args, "speed");
    fields.loop            = ArgBool(args, "loop");
    fields.ikWeight        = ArgFloat(args, "ikWeight");
    fields.blendParameter  = ArgString(args, "blendParameter");
    fields.blendParameterX = ArgString(args, "blendParameterX");
    fields.blendParameterY = ArgString(args, "blendParameterY");
    return fields;
}

void ApplyStateFields(const StateFields& fields, scene::AnimationState& state)
{
    if (fields.sourcePath) {
        state.sourcePath = *fields.sourcePath;
    }
    if (fields.clipName) {
        state.clipName = *fields.clipName;
    }
    if (fields.clipIndex) {
        state.clipIndex = *fields.clipIndex;
    }
    if (fields.speed) {
        state.speed = *fields.speed;
    }
    if (fields.loop) {
        state.loop = *fields.loop;
    }
    if (fields.ikWeight) {
        state.ikWeight = *fields.ikWeight;
    }
    if (fields.blendParameter) {
        state.blendTree1D.paramName = *fields.blendParameter;
    }
    if (fields.blendParameterX) {
        state.blendTree2D.paramX = *fields.blendParameterX;
    }
    if (fields.blendParameterY) {
        state.blendTree2D.paramY = *fields.blendParameterY;
    }
}

/// @brief state 引数を読み、グラフ内の添字を返す。
/// @param[out] stateName state 引数。
/// @param[out] stateIndex グラフ内の添字。
/// @param[out] error 失敗時のエラー。符号は BAD_ARG / STATE_NOT_FOUND。
bool ResolveStateArgument(const OpArgs& args, const GraphEdit& edit, std::string& stateName, int& stateIndex, OpResult& error)
{
    stateName = args.GetString("state");
    if (stateName.empty()) {
        error = OpResult::Err("BAD_ARG", "The target state name is required.");
        return false;
    }
    stateIndex = FindStateIndex(*edit.graph.states, stateName);
    if (stateIndex < 0) {
        error = OpResult::Err("STATE_NOT_FOUND", "State not found: " + stateName);
        return false;
    }
    return true;
}

OpResult BuildRemoveState(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    std::string stateName;
    int stateIndex = -1;
    OpResult error;
    if (!ResolveStateArgument(args, edit, stateName, stateIndex, error)) {
        return error;
    }
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Remove Animator State"),
        [stateName, layerName = edit.layerName](scene::AnimatorComponent& a) {
            // 対象ステートを消し、他ステート/AnyState からの遷移参照も除去する (パネルの DeleteState 相当)。
            const GraphView graph = ViewGraph(a, layerName);
            auto& states = *graph.states;
            states.erase(std::remove_if(states.begin(), states.end(),
                             [&](const scene::AnimationState& s) { return s.name == stateName; }),
                states.end());
            for (auto& s : states) {
                s.transitions.erase(
                    std::remove_if(s.transitions.begin(), s.transitions.end(),
                        [&](const scene::AnimationTransition& t) { return t.toStateName == stateName; }),
                    s.transitions.end());
            }
            auto& any = *graph.anyState;
            any.erase(std::remove_if(any.begin(), any.end(),
                          [&](const scene::AnimationTransition& t) { return t.toStateName == stateName; }),
                any.end());
            if (*graph.defaultState == stateName) {
                *graph.defaultState = states.empty() ? std::string{} : states.front().name;
            }
        }));
}

OpResult BuildAddState(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    const std::string name = args.GetString("name");
    if (name.empty()) {
        return OpResult::Err("BAD_ARG", "State name is required.");
    }
    if (FindStateIndex(*edit.graph.states, name) >= 0) {
        return OpResult::Err("DUPLICATE_STATE", "A state with the same name already exists: " + name);
    }

    scene::AnimationState prototype;
    prototype.name = name;
    if (const std::optional<std::string> mode = ArgString(args, "mode")) {
        if (!ParseAnimationStateMode(*mode, prototype.mode)) {
            return OpResult::Err("BAD_ARG", "mode must be one of clip/blendTree1D/blendTree2D.");
        }
    }
    ApplyStateFields(ReadStateFields(args), prototype);
    const bool setAsDefault = ArgBool(args, "setAsDefault").value_or(false);

    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Add Animator State"),
        [prototype, setAsDefault, layerName = edit.layerName](scene::AnimatorComponent& a) {
            const GraphView graph = ViewGraph(a, layerName);
            graph.states->push_back(prototype);
            // 最初のステートや明示指定時はデフォルトにする。
            if (setAsDefault || graph.defaultState->empty()) {
                *graph.defaultState = prototype.name;
            }
        }));
}

OpResult BuildSetState(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    std::string stateName;
    int stateIndex = -1;
    OpResult error;
    if (!ResolveStateArgument(args, edit, stateName, stateIndex, error)) {
        return error;
    }

    // rename 検証: 新名は空不可、他ステートと衝突不可。
    std::string newName;
    if (const std::optional<std::string> requested = ArgString(args, "name")) {
        newName = *requested;
        if (newName.empty()) {
            return OpResult::Err("BAD_ARG", "name cannot be empty.");
        }
        const int existing = FindStateIndex(*edit.graph.states, newName);
        if (existing >= 0 && existing != stateIndex) {
            return OpResult::Err("DUPLICATE_STATE", "A state with the same name already exists: " + newName);
        }
    }
    // mode / 2Dtype は build 時にパース検証する。
    std::optional<scene::AnimationStateMode> mode;
    if (const std::optional<std::string> requested = ArgString(args, "mode")) {
        scene::AnimationStateMode parsed = scene::AnimationStateMode::Clip;
        if (!ParseAnimationStateMode(*requested, parsed)) {
            return OpResult::Err("BAD_ARG", "mode must be one of clip/blendTree1D/blendTree2D.");
        }
        mode = parsed;
    }
    std::optional<scene::BlendTree2DType> blend2DType;
    if (const std::optional<std::string> requested = ArgString(args, "blend2DType")) {
        scene::BlendTree2DType parsed = scene::BlendTree2DType::SimpleDirectional;
        if (!ParseBlendTree2DType(*requested, parsed)) {
            return OpResult::Err("BAD_ARG", "blend2DType must be one of simpleDirectional/freeformCartesian.");
        }
        blend2DType = parsed;
    }
    const StateFields fields = ReadStateFields(args);
    const bool setAsDefault = ArgBool(args, "setAsDefault").value_or(false);

    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Set Animator State"),
        [stateName, newName, mode, blend2DType, fields, setAsDefault, layerName = edit.layerName]
        (scene::AnimatorComponent& a) {
            const GraphView graph = ViewGraph(a, layerName);
            const int index = FindStateIndex(*graph.states, stateName);
            if (index < 0) {
                return;
            }
            scene::AnimationState& s = (*graph.states)[static_cast<size_t>(index)];
            if (mode) {
                s.mode = *mode;
            }
            ApplyStateFields(fields, s);
            if (blend2DType) {
                s.blendTree2D.type = *blend2DType;
            }
            if (setAsDefault) {
                *graph.defaultState = s.name;
            }
            // rename は参照追従のため最後に行う (s は無効になり得るので name 取得後)。
            if (!newName.empty() && newName != stateName) {
                RenameAnimatorState(a, stateName, newName);
            }
        }));
}
/// @}

/// @name BlendTree Motion
/// @{

/// @brief add_motion と set_motion が共有する、Motion の部分指定。指定されたキーだけを書き換える。
struct MotionFields {
    std::optional<std::string> sourcePath; ///< モーションの元のアセットのパス。未指定なら変更しない。
    std::optional<std::string> clipName; ///< クリップ名。未指定なら変更しない。
    std::optional<int>         clipIndex; ///< クリップの番号。未指定なら変更しない。
    std::optional<float>       threshold; ///< しきい値。未指定なら変更しない。
    std::optional<float>       posX; ///< ブレンド空間での X 位置。未指定なら変更しない。
    std::optional<float>       posY; ///< ブレンド空間での Y 位置。未指定なら変更しない。
    std::optional<float>       speed; ///< 再生速度。未指定なら変更しない。
    std::optional<float>       ikWeight; ///< IK の重み。未指定なら変更しない。
};

MotionFields ReadMotionFields(const OpArgs& args)
{
    MotionFields fields;
    fields.sourcePath = ArgString(args, "sourcePath");
    fields.clipName   = ArgString(args, "clipName");
    fields.clipIndex  = ArgInt(args, "clipIndex");
    fields.threshold  = ArgFloat(args, "threshold");
    fields.posX       = ArgFloat(args, "posX");
    fields.posY       = ArgFloat(args, "posY");
    fields.speed      = ArgFloat(args, "speed");
    fields.ikWeight   = ArgFloat(args, "ikWeight");
    return fields;
}

void ApplyMotionFields(const MotionFields& fields, scene::BlendTreeMotion& motion)
{
    if (fields.sourcePath) {
        motion.sourcePath = *fields.sourcePath;
    }
    if (fields.clipName) {
        motion.clipName = *fields.clipName;
    }
    if (fields.clipIndex) {
        motion.clipIndex = *fields.clipIndex;
    }
    if (fields.threshold) {
        motion.threshold = *fields.threshold;
    }
    if (fields.posX) {
        motion.posX = *fields.posX;
    }
    if (fields.posY) {
        motion.posY = *fields.posY;
    }
    if (fields.speed) {
        motion.speed = *fields.speed;
    }
    if (fields.ikWeight) {
        motion.ikWeight = *fields.ikWeight;
    }
}

/// @brief Motion 編集の対象 (BlendTree のステートと、必要なら Motion の添字)。
struct MotionTarget {
    std::string stateName;       ///< 対象ステート名。
    bool        is2D = false;    ///< BlendTree2D か (false なら 1D)。
    int         motionIndex = -1; ///< 既存 Motion の添字。add では使わない。
};

/// @brief state 引数が BlendTree であること、既存 Motion を指す型なら motionIndex が範囲内であることを確かめる。
/// @param[in] needsMotionIndex set / remove のとき true。
/// @param[out] error 失敗時のエラー。符号は BAD_ARG / STATE_NOT_FOUND / NOT_BLEND_TREE / MOTION_NOT_FOUND。
bool ResolveMotionTarget(const OpArgs& args, const GraphEdit& edit, bool needsMotionIndex, MotionTarget& target, OpResult& error)
{
    int stateIndex = -1;
    if (!ResolveStateArgument(args, edit, target.stateName, stateIndex, error)) {
        return false;
    }
    const scene::AnimationState& state = (*edit.graph.states)[static_cast<size_t>(stateIndex)];
    target.is2D = state.mode == scene::AnimationStateMode::BlendTree2D;
    if (state.mode != scene::AnimationStateMode::BlendTree1D && !target.is2D) {
        error = OpResult::Err("NOT_BLEND_TREE", "This state is not a BlendTree: " + target.stateName);
        return false;
    }
    if (!needsMotionIndex) {
        return true;
    }
    const std::vector<scene::BlendTreeMotion>& motions = target.is2D ? state.blendTree2D.motions : state.blendTree1D.motions;
    if (!args.Has("motionIndex")) {
        error = OpResult::Err("BAD_ARG", "motionIndex is required.");
        return false;
    }
    target.motionIndex = args.GetInt("motionIndex");
    if (target.motionIndex < 0 || target.motionIndex >= static_cast<int>(motions.size())) {
        error = OpResult::Err("MOTION_NOT_FOUND", "motionIndex is out of range.");
        return false;
    }
    return true;
}

/// @brief ステート内の Motion 一覧を、実行時に引き直して返す。ステートが無ければ nullptr。
std::vector<scene::BlendTreeMotion>* FindMotionList(scene::AnimatorComponent& animator, const std::string& layerName,
                                                    const std::string& stateName, bool is2D)
{
    const GraphView graph = ViewGraph(animator, layerName);
    const int index = FindStateIndex(*graph.states, stateName);
    if (index < 0) {
        return nullptr;
    }
    scene::AnimationState& state = (*graph.states)[static_cast<size_t>(index)];
    return is2D ? &state.blendTree2D.motions : &state.blendTree1D.motions;
}

OpResult BuildAddMotion(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    MotionTarget target;
    OpResult error;
    if (!ResolveMotionTarget(args, edit, false, target, error)) {
        return error;
    }
    scene::BlendTreeMotion added;
    ApplyMotionFields(ReadMotionFields(args), added);
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Add BlendTree Motion"),
        [target, added, layerName = edit.layerName](scene::AnimatorComponent& a) {
            if (auto* motions = FindMotionList(a, layerName, target.stateName, target.is2D)) {
                motions->push_back(added);
            }
        }));
}

OpResult BuildSetMotion(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    MotionTarget target;
    OpResult error;
    if (!ResolveMotionTarget(args, edit, true, target, error)) {
        return error;
    }
    const MotionFields fields = ReadMotionFields(args);
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Set BlendTree Motion"),
        [target, fields, layerName = edit.layerName](scene::AnimatorComponent& a) {
            auto* motions = FindMotionList(a, layerName, target.stateName, target.is2D);
            if (motions == nullptr || target.motionIndex >= static_cast<int>(motions->size())) {
                return;
            }
            ApplyMotionFields(fields, (*motions)[static_cast<size_t>(target.motionIndex)]);
        }));
}

OpResult BuildRemoveMotion(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    MotionTarget target;
    OpResult error;
    if (!ResolveMotionTarget(args, edit, true, target, error)) {
        return error;
    }
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Remove BlendTree Motion"),
        [target, layerName = edit.layerName](scene::AnimatorComponent& a) {
            auto* motions = FindMotionList(a, layerName, target.stateName, target.is2D);
            if (motions != nullptr && target.motionIndex < static_cast<int>(motions->size())) {
                motions->erase(motions->begin() + target.motionIndex);
            }
        }));
}
/// @}

/// @name 遷移と条件
/// @{

/// @brief 遷移の持ち主 (Any State か、指定ステートか)。
struct TransitionSource {
    bool        isAnyState = true; ///< from 省略・空・"AnyState" のとき true。
    std::string fromName;          ///< isAnyState が false のときの from ステート名。
};

/// @brief from 引数を読み、遷移の持ち主を決める。from 省略 = Any State 遷移。
/// @param[out] error 失敗時のエラー。符号は STATE_NOT_FOUND。
bool ResolveTransitionSource(const OpArgs& args, const GraphEdit& edit, TransitionSource& source, OpResult& error)
{
    const std::string from = args.GetString("from");
    source.isAnyState = from.empty() || from == "AnyState";
    source.fromName   = source.isAnyState ? std::string{} : from;
    if (!source.isAnyState && FindStateIndex(*edit.graph.states, source.fromName) < 0) {
        error = OpResult::Err("STATE_NOT_FOUND", "from state not found: " + source.fromName);
        return false;
    }
    return true;
}

/// @brief 持ち主の遷移一覧を引く。ステートが無ければ nullptr。
std::vector<scene::AnimationTransition>* FindTransitions(const GraphView& graph, const TransitionSource& source)
{
    if (source.isAnyState) {
        return graph.anyState;
    }
    for (auto& state : *graph.states)
        if (state.name == source.fromName) {
            return &state.transitions;
        }
    return nullptr;
}

/// @brief transitionIndex 引数を読み、持ち主の遷移一覧の範囲内か確かめる。
/// @param[out] error 失敗時のエラー。符号は BAD_ARG / TRANSITION_NOT_FOUND。
bool ResolveTransitionIndex(const OpArgs& args, const GraphEdit& edit, const TransitionSource& source, int& transitionIndex, OpResult& error)
{
    if (!args.Has("transitionIndex")) {
        error = OpResult::Err("BAD_ARG", "transitionIndex is required.");
        return false;
    }
    transitionIndex = args.GetInt("transitionIndex");
    const std::vector<scene::AnimationTransition>* transitions = FindTransitions(edit.graph, source);
    if (transitionIndex < 0 || transitions == nullptr || transitionIndex >= static_cast<int>(transitions->size())) {
        error = OpResult::Err("TRANSITION_NOT_FOUND", "transitionIndex is out of range.");
        return false;
    }
    return true;
}

OpResult BuildRemoveTransition(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    TransitionSource source;
    OpResult error;
    if (!ResolveTransitionSource(args, edit, source, error)) {
        return error;
    }
    int transitionIndex = -1;
    if (!ResolveTransitionIndex(args, edit, source, transitionIndex, error)) {
        return error;
    }
    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Remove Animator Transition"),
        [source, transitionIndex, layerName = edit.layerName](scene::AnimatorComponent& a) {
            auto* transitions = FindTransitions(ViewGraph(a, layerName), source);
            if (transitions == nullptr || transitionIndex >= static_cast<int>(transitions->size())) {
                return;
            }
            transitions->erase(transitions->begin() + transitionIndex);
        }));
}

OpResult BuildAddTransition(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    TransitionSource source;
    OpResult error;
    if (!ResolveTransitionSource(args, edit, source, error)) {
        return error;
    }
    const std::string toName = args.GetString("to");
    if (toName.empty()) {
        return OpResult::Err("BAD_ARG", "The to state name is required.");
    }
    if (FindStateIndex(*edit.graph.states, toName) < 0) {
        return OpResult::Err("STATE_NOT_FOUND", "to state not found: " + toName);
    }
    for (const auto& existing : *FindTransitions(edit.graph, source))
        if (existing.toStateName == toName) {
            return OpResult::Err("DUPLICATE_TRANSITION", "A transition to the same target already exists: " + toName);
        }

    // 任意の初期設定。指定されたキーだけを上書きする。
    scene::AnimationTransition prototype;
    prototype.toStateName = toName;
    if (const auto value = ArgBool(args, "hasExitTime")) {
        prototype.hasExitTime = *value;
    }
    if (const auto value = ArgFloat(args, "exitTime")) {
        prototype.exitTime = *value;
    }
    if (const auto value = ArgBool(args, "fixedDuration")) {
        prototype.fixedDuration = *value;
    }
    if (const auto value = ArgFloat(args, "transitionDuration")) {
        prototype.transitionDuration = *value;
    }
    if (const auto value = ArgBool(args, "interruptActiveBlend")) {
        prototype.interruptActiveBlend = *value;
    }

    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Add Animator Transition"),
        [source, prototype, layerName = edit.layerName](scene::AnimatorComponent& a) {
            if (auto* transitions = FindTransitions(ViewGraph(a, layerName), source)) {
                transitions->push_back(prototype);
            }
        }));
}

OpResult BuildSetCondition(const OpContext& context, const OpArgs& args, GraphEdit& edit)
{
    TransitionSource source;
    OpResult error;
    if (!ResolveTransitionSource(args, edit, source, error)) {
        return error;
    }
    int transitionIndex = -1;
    if (!ResolveTransitionIndex(args, edit, source, transitionIndex, error)) {
        return error;
    }
    const std::string action = args.GetString("action");
    if (action != "add" && action != "update" && action != "remove" && action != "clear") {
        return OpResult::Err("BAD_ARG", "action must be one of add/update/remove/clear.");
    }

    // add / update は条件の中身を build 時に検証する。
    scene::AnimatorCondition prototype;
    if (action == "add" || action == "update") {
        const std::string paramName = args.GetString("parameter");
        if (paramName.empty()) {
            return OpResult::Err("BAD_ARG", "The parameter name is required.");
        }
        const auto& parameters = edit.target.animator->parameters;
        const bool paramExists = std::any_of(parameters.begin(), parameters.end(),
            [&](const scene::AnimatorParameter& p) { return p.name == paramName; });
        if (!paramExists) {
            return OpResult::Err("PARAM_NOT_FOUND", "Parameter not found: " + paramName);
        }
        scene::ConditionOp op = scene::ConditionOp::Greater;
        if (!ParseConditionOp(args.GetString("op"), op)) {
            return OpResult::Err("BAD_ARG", "op must be one of greater/less/equal/notEqual/true/false.");
        }
        prototype.paramName = paramName;
        prototype.op = op;
        if (ConditionOpUsesThreshold(op)) {
            if (const auto threshold = ArgFloat(args, "threshold")) {
                prototype.threshold = *threshold;
            }
        }
    }
    int conditionIndex = -1;
    if (action == "update" || action == "remove") {
        if (!args.Has("conditionIndex")) {
            return OpResult::Err("BAD_ARG", "conditionIndex is required.");
        }
        conditionIndex = args.GetInt("conditionIndex");
        const auto& conditions = (*FindTransitions(edit.graph, source))[static_cast<size_t>(transitionIndex)].conditions;
        if (conditionIndex < 0 || conditionIndex >= static_cast<int>(conditions.size())) {
            return OpResult::Err("CONDITION_NOT_FOUND", "conditionIndex is out of range.");
        }
    }

    return DeferredResult(MakeAnimatorEditCommand(context, edit.target.instanceId,
        HistoryLabel(context, "Edit Animator Condition"),
        [source, transitionIndex, action, prototype, conditionIndex, layerName = edit.layerName]
        (scene::AnimatorComponent& a) {
            auto* transitions = FindTransitions(ViewGraph(a, layerName), source);
            if (transitions == nullptr || transitionIndex >= static_cast<int>(transitions->size())) {
                return;
            }
            auto& conditions = (*transitions)[static_cast<size_t>(transitionIndex)].conditions;
            if (action == "add") {
                conditions.push_back(prototype);
            } else if (action == "clear") {
                conditions.clear();
            } else if (action == "remove") {
                if (conditionIndex < static_cast<int>(conditions.size())) {
                    conditions.erase(conditions.begin() + conditionIndex);
                }
            } else if (action == "update") {
                if (conditionIndex < static_cast<int>(conditions.size())) {
                    conditions[static_cast<size_t>(conditionIndex)] = prototype;
                }
            }
        }));
}
/// @}

/// @brief ステート関連の引数宣言 (add_state / set_state が共有する部分)。
std::vector<OpParam> StateFieldParams()
{
    return {
        MakeParam("sourcePath", OpParamType::String, "Path of the source asset the clip is imported from"),
        MakeParam("clipName", OpParamType::String, "Clip name"),
        MakeParam("clipIndex", OpParamType::Int, "Clip index"),
        MakeParam("speed", OpParamType::Float, "Playback speed"),
        MakeParam("loop", OpParamType::Bool, "Whether to loop"),
        MakeParam("ikWeight", OpParamType::Float, "IK weight"),
        MakeParam("blendParameter", OpParamType::String, "Name of the parameter that drives the BlendTree1D"),
        MakeParam("blendParameterX", OpParamType::String, "Name of the X-axis parameter of the BlendTree2D"),
        MakeParam("blendParameterY", OpParamType::String, "Name of the Y-axis parameter of the BlendTree2D"),
        MakeParam("setAsDefault", OpParamType::Bool, "Whether to make it the default state"),
    };
}

/// @brief Motion 関連の引数宣言 (add_motion / set_motion が共有する部分)。
std::vector<OpParam> MotionFieldParams()
{
    return {
        MakeParam("sourcePath", OpParamType::String, "Path of the source asset the clip is imported from"),
        MakeParam("clipName", OpParamType::String, "Clip name"),
        MakeParam("clipIndex", OpParamType::Int, "Clip index"),
        MakeParam("threshold", OpParamType::Float, "Threshold of the BlendTree1D"),
        MakeParam("posX", OpParamType::Float, "X position in the BlendTree2D"),
        MakeParam("posY", OpParamType::Float, "Y position in the BlendTree2D"),
        MakeParam("speed", OpParamType::Float, "Playback speed"),
        MakeParam("ikWeight", OpParamType::Float, "IK weight"),
    };
}

/// @brief 配列を末尾へつなぐ。
std::vector<OpParam> Concat(std::vector<OpParam> head, std::vector<OpParam> tail)
{
    head.insert(head.end(), std::make_move_iterator(tail.begin()), std::make_move_iterator(tail.end()));
    return head;
}

} // namespace

void RegisterAnimatorGraphOperators(OperatorRegistry& registry)
{
    registry.Register(MakeGraphOperator("animation.add_parameter", "Add Animator Parameter",
        "Adds a parameter to an Animator. type defaults to float.",
        "Add Animator Parameter",
        { MakeParam("name", OpParamType::String, "Parameter name (required)"),
          MakeParam("type", OpParamType::String, "float / int / bool / trigger"),
          MakeParam("value", OpParamType::Data, "Initial value. A number or a boolean, matching the type") },
        BuildAddParameter));
    registry.Register(MakeGraphOperator("animation.remove_parameter", "Remove Animator Parameter",
        "Removes a parameter from an Animator. Transition conditions that reference it are kept.",
        "Remove Animator Parameter",
        { MakeParam("name", OpParamType::String, "Parameter name (required)") },
        BuildRemoveParameter));

    registry.Register(MakeGraphOperator("animation.add_state", "Add Animator State",
        "Adds a state. It becomes the default state if it is the first state or setAsDefault is set.",
        "Add Animator State",
        Concat({ MakeParam("name", OpParamType::String, "State name (required)"),
                 MakeParam("mode", OpParamType::String, "clip / blendTree1D / blendTree2D") },
               StateFieldParams()),
        BuildAddState));
    registry.Register(MakeGraphOperator("animation.remove_state", "Remove Animator State",
        "Removes a state and the transitions that point to it.",
        "Remove Animator State",
        { MakeParam("state", OpParamType::String, "Target state name (required)") },
        BuildRemoveState));
    registry.Register(MakeGraphOperator("animation.set_state", "Set Animator State",
        "Partially updates a state's settings. Renaming with name also updates transition references.",
        "Set Animator State",
        Concat({ MakeParam("state", OpParamType::String, "Target state name (required)"),
                 MakeParam("name", OpParamType::String, "New state name"),
                 MakeParam("mode", OpParamType::String, "clip / blendTree1D / blendTree2D"),
                 MakeParam("blend2DType", OpParamType::String, "simpleDirectional / freeformCartesian") },
               StateFieldParams()),
        BuildSetState));

    registry.Register(MakeGraphOperator("animation.add_motion", "Add BlendTree Motion",
        "Adds a Motion to a BlendTree state.",
        "Add BlendTree Motion",
        Concat({ MakeParam("state", OpParamType::String, "BlendTree state name (required)") }, MotionFieldParams()),
        BuildAddMotion));
    registry.Register(MakeGraphOperator("animation.set_motion", "Set BlendTree Motion",
        "Partially updates a Motion of a BlendTree.",
        "Set BlendTree Motion",
        Concat({ MakeParam("state", OpParamType::String, "BlendTree state name (required)"),
                 MakeParam("motionIndex", OpParamType::Int, "Motion index (required)") },
               MotionFieldParams()),
        BuildSetMotion));
    registry.Register(MakeGraphOperator("animation.remove_motion", "Remove BlendTree Motion",
        "Removes a Motion from a BlendTree.",
        "Remove BlendTree Motion",
        { MakeParam("state", OpParamType::String, "BlendTree state name (required)"),
          MakeParam("motionIndex", OpParamType::Int, "Motion index (required)") },
        BuildRemoveMotion));

    registry.Register(MakeGraphOperator("animation.add_transition", "Add Animator Transition",
        "Adds a transition. Omitting from makes it an Any State transition.",
        "Add Animator Transition",
        { MakeParam("from", OpParamType::String, "Source state name. Omit it or use AnyState for Any State"),
          MakeParam("to", OpParamType::String, "Destination state name (required)"),
          MakeParam("hasExitTime", OpParamType::Bool, "Whether to transition at the exit time"),
          MakeParam("exitTime", OpParamType::Float, "Exit time (normalized)"),
          MakeParam("fixedDuration", OpParamType::Bool, "Whether the transition duration is in seconds"),
          MakeParam("transitionDuration", OpParamType::Float, "Transition duration"),
          MakeParam("interruptActiveBlend", OpParamType::Bool, "Whether to allow interruption during blending") },
        BuildAddTransition));
    registry.Register(MakeGraphOperator("animation.remove_transition", "Remove Animator Transition",
        "Removes a transition.",
        "Remove Animator Transition",
        { MakeParam("from", OpParamType::String, "Source state name. Omit it or use AnyState for Any State"),
          MakeParam("transitionIndex", OpParamType::Int, "Transition index (required)") },
        BuildRemoveTransition));
    registry.Register(MakeGraphOperator("animation.set_condition", "Edit Animator Condition",
        "Adds, updates, removes or clears transition conditions (add / update / remove / clear).",
        "Edit Animator Condition",
        { MakeParam("from", OpParamType::String, "Source state name. Omit it or use AnyState for Any State"),
          MakeParam("transitionIndex", OpParamType::Int, "Transition index (required)"),
          MakeParam("action", OpParamType::String, "add / update / remove / clear (required)"),
          MakeParam("parameter", OpParamType::String, "Name of the parameter the condition checks, for add / update"),
          MakeParam("op", OpParamType::String, "greater / less / equal / notEqual / true / false"),
          MakeParam("threshold", OpParamType::Float, "Threshold. Not used with true / false"),
          MakeParam("conditionIndex", OpParamType::Int, "Index of the target for update / remove") },
        BuildSetCondition));
}

} // namespace fbzz::editor
