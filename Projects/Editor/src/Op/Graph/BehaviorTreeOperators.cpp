/// @file    BehaviorTreeOperators.cpp
/// @brief   Behavior Tree の Operator の登録。bt.auto_layout はここ、構造編集は BehaviorTreeEditOperators.cpp。
/// @author  Hasegawa Jin
/// @date    2026-08-22
///
/// bt.auto_layout は path を省略すると今開いているドキュメントをパネルへ頼んで整列し、path を渡すとそのファイルを整列する。
/// 構造編集 (bt.node_* / bt.blackboard_* / bt.repair / bt.template_apply) は AI のバスもパネル外の呼び出しも同じ Operator を通る。
/// 実装は Editor/GraphEditor/BehaviorTreeOps.hpp (パネルと AI ハンドラ共通) が担う。
/// @see Docs/design/editor-operator-model.md §6 Step 5
#include <Editor/Op/OperatorGroups.hpp>

#include "BehaviorTreeEditOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/BehaviorTreeOps.hpp>
#include <Editor/Op/Graph/BehaviorTreeDocument.hpp>

#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

void RegisterBehaviorTreeOperators(OperatorRegistry& registry)
{
    // path を省略した呼び出しは Behavior Tree パネルが開いているドキュメントに対して働く。
    // レイアウトも dirty 状態も「今開いている木」単位で、閉じたファイルへ直接書くとパネルの編集中モデルと
    // 食い違う 2 つの真実ができる (Animation と同じ理由)。path を渡した呼び出しはファイルを直接編集し、
    // パネルが同じファイルを開いていてもパネルの Undo には載らない。
    const auto canLayout = [](const OpContext& c, const OpArgs& args) {
        return !args.GetString("path").empty() || !c.ctx.behaviorTreeEditorPath.empty();
    };

    EditorOperator op;
    op.id        = "bt.auto_layout";
    op.label     = "Auto Layout Behavior Tree";
    op.category  = "Behavior Tree";
    op.desc      = "Rearranges the nodes of a Behavior Tree into columns by depth. If path is omitted, the open document is the target."
                   "Same implementation as bt_auto_layout of the AI, so the coordinates are identical whichever you use to align.";
    op.caution   = "The existing node layout is lost.";
    // path を渡した場合の座標は .behaviortree 側の情報で Undo を履歴へ積む。省略した場合の Undo はパネルが持つ。
    // 省略時は Undo を積まないので Mutation にはせず Action のままにする。
    op.kind      = OpKind::Action;
    op.undoLabel = "Auto Layout Behavior Tree";
    op.deferredApply = true;

    OpParam pathParam;
    pathParam.name     = "path";
    pathParam.type     = OpParamType::String;
    pathParam.desc     = "A .behaviortree under projectRoot. If omitted, the open document.";
    pathParam.required = false;
    op.params  = { pathParam };

    op.poll      = canLayout;
    op.exec      = [](OpContext& c, const OpArgs& args) -> OpResult {
        const std::string path = args.GetString("path");
        if (path.empty()) {
            // 実体はパネルが持つドキュメントなので、要求を渡すだけにする。パネルは Undo スタックと
            // 選択状態を自分で持ち、外から中身だけ書き換えると整列前へ戻せなくなる (PushUndo を通らない)。
            c.ctx.requests.Post(request::AutoLayoutBehaviorTree{});
            return OpResult::Ok();
        }
        return btdoc::BuildTreeEdit(c, path, "Auto Layout Behavior Tree",
            [](fbzz::ai::BehaviorTreeAsset& tree, OpData&) -> OpResult {
                // 間隔の定数ごと共有実装が持つ。数値を写すとノード幅を変えた瞬間に黙ってずれる。
                btops::AutoLayout(tree);
                return OpResult::Ok();
            });
    };
    registry.Register(std::move(op));

    RegisterBehaviorTreeEditOperators(registry);
}

} // namespace fbzz::editor
