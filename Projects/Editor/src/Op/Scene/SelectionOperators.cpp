/// @file    SelectionOperators.cpp
/// @brief   GameObject の選択を instanceId の列で置き換える Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの selection.set は、かつてハンドラーの中に実体を持っていた。選択の置き換えはここへ寄せ、バスは ids を渡して呼ぶだけにする。
/// @note 選択は Undo 履歴に載らない (シーンの中身の変更ではない)。
/// @see Docs/design/editor-operator-model.md
#include "SelectionOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>

#include <vector>

namespace fbzz::editor {

namespace {

/// @brief selection.set。ids に見つかった GameObject を選択にし、見つからなかった数を返す。
/// @note dryRun は選択を変えず、解決できた数と見つからない数を返す。
OpResult SetSelection(OpContext& context, const OpArgs& args)
{
    EditorContext& ctx = context.ctx;
    scene::Scene* activeScene = ctx.activeScene;
    if (activeScene == nullptr) {
        return OpResult::Err("NO_SCENE", "アクティブシーンがありません");
    }
    const OpData* ids = args.GetData("ids");
    if (ids == nullptr || !ids->IsArray()) {
        return OpResult::Err("BAD_ARG", "ids 配列が必要です");
    }
    std::vector<scene::EntityID> resolved;
    int missing = 0;
    for (const OpData& idValue : ids->AsArray()) {
        if (!idValue.IsString()) {
            continue;
        }
        if (scene::GameObject* go = activeScene->FindByGuid(idValue.AsString())) {
            resolved.push_back(go->GetID());
        } else {
            ++missing;
        }
    }
    OpResult result;
    if (args.GetBool("dryRun")) {
        result.data.Set("dryRun", OpData(true));
        result.data.Set("resolved", OpData(static_cast<int>(resolved.size())));
        result.data.Set("missing", OpData(missing));
        return result;
    }
    // AI が選んだものは人が確かめる対象なので、畳まれた親を開いてでも Hierarchy に出す。
    SelectEntities(ctx, std::move(resolved));
    result.data.Set("selected", OpData(static_cast<int>(ctx.selectedEntities.size())));
    result.data.Set("missing", OpData(missing));
    return result;
}

} // namespace

void RegisterSelectionOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "selection.set";
    op.label = "Set Selection";
    op.category = "Selection";
    op.desc = "GameObject の選択を ids (instanceId の配列) で置き換える。先頭がプライマリ選択になる。";
    op.kind = OpKind::Action;
    op.dialog = OpDialog::NONE;

    OpParam ids;
    ids.name = "ids";
    ids.type = OpParamType::Data;
    ids.desc = "選択する GameObject の instanceId の配列";
    ids.required = false;
    OpParam dryRun;
    dryRun.name = "dryRun";
    dryRun.type = OpParamType::Bool;
    dryRun.desc = "選択を変えず、解決できる数と見つからない数だけ返す (AI バスの dryRun)";
    dryRun.required = false;
    op.params = { ids, dryRun };
    op.exec = SetSelection;
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
