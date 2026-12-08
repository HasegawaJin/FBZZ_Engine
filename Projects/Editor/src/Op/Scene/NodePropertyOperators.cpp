/// @file    NodePropertyOperators.cpp
/// @brief   GameObject の属性 (有効・タグ・レイヤー) を変える Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの node.setActive / node.setTag / node.setLayer は、かつてハンドラーの中に編集の実体を持っていた。操作の定義を Operator 1 つに寄せ、バスは引数を読んでこの Operator を呼ぶだけにする。
/// @note 3 つとも適用前の command を返す (deferredApply)。バスの transaction が複数の編集を 1 つの履歴へ束ねるため、適用は呼び出し側が行う。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include <Editor/EditorContext.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief layer 引数の許容範囲。Unity 互換の 32 レイヤー。
constexpr int MAX_LAYER_INDEX = 31;

/// @brief node 引数で対象を引く。省略時は選択中の GameObject。
scene::GameObject* ResolveTarget(const OpContext& context, const std::string& nodeId)
{
    if (context.ctx.activeScene == nullptr) {
        return nullptr;
    }
    if (nodeId.empty()) {
        return context.ctx.GetSelectedGO();
    }
    return context.ctx.activeScene->FindByGuid(nodeId);
}

/// @brief 3 つの Operator が共有する node 引数の宣言。
OpParam NodeParameter()
{
    OpParam param;
    param.name     = "node";
    param.type     = OpParamType::NodeId;
    param.desc     = "対象の GameObject。省略すると選択中のもの";
    param.required = false;
    return param;
}

/// @brief 履歴に出す名前。AI 経由の編集を editor.undoHistory で見分けられるよう、自動実行のときだけ接頭辞を付ける。
std::string HistoryLabel(const OpContext& context, const char* label)
{
    if (context.source == OpInvocationSource::AUTOMATION) {
        return std::string("AI: ") + label;
    }
    return label;
}

/// @brief 属性 1 つを書き換える (適用 / 取り消し) command を作る。
/// @param[in] context 実行文脈。シーンと dirty 通知を取る。
/// @param[in] label 履歴に出す名前。
/// @param[in] instanceId 対象 GameObject の instanceId。実行のたびに引き直す (Undo / Redo の途中でシーンが入れ替わっても取り違えない)。
/// @param[in] apply 適用時に GameObject へ書く処理。
/// @param[in] revert 取り消し時に GameObject へ書く処理。
std::unique_ptr<ICommand> MakeAttributeCommand(const OpContext& context, std::string label, std::string instanceId,
                                               std::function<void(scene::GameObject&)> apply,
                                               std::function<void(scene::GameObject&)> revert)
{
    scene::Scene* activeScene = context.ctx.activeScene;
    const std::function<void()> markDirty = context.ctx.markSceneDirty;
    const auto run = [activeScene, instanceId, markDirty](const std::function<void(scene::GameObject&)>& write) {
        if (scene::GameObject* target = activeScene->FindByGuid(instanceId)) {
            write(*target);
        }
        if (markDirty) {
            markDirty();
        }
    };
    return std::make_unique<LambdaCommand>(std::move(label),
        [run, apply]() { run(apply); },
        [run, revert]() { run(revert); });
}

/// @brief 3 つの Operator に共通の部分 (宣言・対象の解決) を組み立てる。
EditorOperator MakeNodeAttributeOperator(const char* id, const char* label, const char* desc, const char* undoLabel)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = "Edit";
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    op.poll = [](const OpContext& context, const OpArgs& args) {
        return ResolveTarget(context, args.GetString("node")) != nullptr;
    };
    return op;
}

void RegisterSetActiveOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeNodeAttributeOperator("node.set_active", "Set Node Active",
        "GameObject の有効 / 無効を切り替える。node を省略すると選択中のものが対象。", "Set Node Active");

    OpParam activeParam;
    activeParam.name = "active";
    activeParam.type = OpParamType::Bool;
    activeParam.desc = "true で有効、false で無効";
    op.params = { NodeParameter(), activeParam };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* target = ResolveTarget(context, args.GetString("node"));
        if (target == nullptr) {
            return OpResult::Err("NO_NODE", "対象の GameObject が見つかりません");
        }
        const bool active = args.GetBool("active");
        const bool previous = target->activeSelf();
        OpResult result;
        result.command = MakeAttributeCommand(context, HistoryLabel(context, "Set Node Active"), target->instanceId,
            [active](scene::GameObject& node) { node.SetActive(active); },
            [previous](scene::GameObject& node) { node.SetActive(previous); });
        result.commandApplied = false;
        return result;
    };
    registry.Register(std::move(op));
}

void RegisterSetTagOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeNodeAttributeOperator("node.set_tag", "Set Node Tag",
        "GameObject のタグを変える。node を省略すると選択中のものが対象。", "Set Node Tag");

    OpParam tagParam;
    tagParam.name = "tag";
    tagParam.type = OpParamType::String;
    tagParam.desc = "新しいタグ (空は不可)";
    op.params = { NodeParameter(), tagParam };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* target = ResolveTarget(context, args.GetString("node"));
        if (target == nullptr) {
            return OpResult::Err("NO_NODE", "対象の GameObject が見つかりません");
        }
        const std::string tag = args.GetString("tag");
        if (tag.empty()) {
            return OpResult::Err("BAD_ARG", "tag が空です");
        }
        const std::string previous = target->tag;
        OpResult result;
        result.command = MakeAttributeCommand(context, HistoryLabel(context, "Set Node Tag"), target->instanceId,
            [tag](scene::GameObject& node) { node.tag = tag; },
            [previous](scene::GameObject& node) { node.tag = previous; });
        result.commandApplied = false;
        return result;
    };
    registry.Register(std::move(op));
}

void RegisterSetLayerOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeNodeAttributeOperator("node.set_layer", "Set Node Layer",
        "GameObject のレイヤー (0〜31) を変える。node を省略すると選択中のものが対象。", "Set Node Layer");

    OpParam layerParam;
    layerParam.name     = "layer";
    layerParam.type     = OpParamType::Int;
    layerParam.desc     = "レイヤー番号 (0〜31)";
    layerParam.hasRange = true;
    layerParam.minValue = 0.0f;
    layerParam.maxValue = static_cast<float>(MAX_LAYER_INDEX);
    op.params = { NodeParameter(), layerParam };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        scene::GameObject* target = ResolveTarget(context, args.GetString("node"));
        if (target == nullptr) {
            return OpResult::Err("NO_NODE", "対象の GameObject が見つかりません");
        }
        const int layer = args.GetInt("layer");
        const int previous = target->layer;
        OpResult result;
        result.command = MakeAttributeCommand(context, HistoryLabel(context, "Set Node Layer"), target->instanceId,
            [layer](scene::GameObject& node) { node.layer = layer; },
            [previous](scene::GameObject& node) { node.layer = previous; });
        result.commandApplied = false;
        return result;
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterNodePropertyOperators(OperatorRegistry& registry)
{
    RegisterSetActiveOperator(registry);
    RegisterSetTagOperator(registry);
    RegisterSetLayerOperator(registry);
}

} // namespace fbzz::editor
