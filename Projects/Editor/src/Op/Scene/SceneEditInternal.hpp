/// @file    SceneEditInternal.hpp
/// @brief   シーン編集 Operator (node / transform / component / material / prefab) の内部登録関数と共有の補助。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note Op 層の内部ヘッダー。登録は NodeOperators.cpp (RegisterNodeOperators) と InspectorOperators.cpp (RegisterInspectorOperators) が呼ぶ。AI バスの型は含めない。
/// @note どの Operator も deferredApply で、適用前の command を返す。適用は Invoke (UndoStack::Execute) か AI バスの Dispatcher が行う。
#pragma once

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

/// @name 登録関数
/// @{

/// @brief node.delete / node.duplicate / node.reparent / transform.set を登録する。
void RegisterNodeEditOperators(OperatorRegistry& registry);

/// @brief prefab.create / prefab.apply / prefab.revert / prefab.instantiate_asset を登録する。
void RegisterPrefabEditOperators(OperatorRegistry& registry);

/// @brief component.add / component.remove / component.set_field を登録する。
void RegisterComponentEditOperators(OperatorRegistry& registry);

/// @brief material.assign / material.set_override / material.asset.set_shader を登録する。
void RegisterMaterialEditOperators(OperatorRegistry& registry);

/// @}

/// @brief シーン編集 Operator が共有する履歴名・診断・引数宣言の補助。
namespace scene_edit {

/// @brief 履歴に出す名前。自動実行 (AI) のときだけ "AI: " を付け、editor.undoHistory で経路を見分けられるようにする。
inline std::string HistoryLabel(const OpContext& context, const std::string& label)
{
    return context.source == OpInvocationSource::AUTOMATION ? "AI: " + label : label;
}

/// @brief アクティブシーンが無いときの失敗。
inline OpResult NoScene()
{
    return OpResult::Err("NO_SCENE", "アクティブシーンがありません");
}

/// @brief 対象の GameObject が無いときの失敗。
inline OpResult NodeNotFound(const std::string& nodeId)
{
    return OpResult::Err("NODE_NOT_FOUND", "NodeId が見つかりません: " + nodeId);
}

/// @brief 適用前の command を載せた成功の結果を作る。
/// @param[in] command 未適用の command。
inline OpResult Deferred(std::unique_ptr<ICommand> command)
{
    OpResult result;
    result.command        = std::move(command);
    result.commandApplied = false;
    return result;
}

/// @brief シーンが変わったことを通知する関数。command の適用・取り消しのたびに呼ぶ。
/// @note 通知関数は呼び出しの時点の ctx から引く。command より ctx が長く生きる前提。
inline std::function<void()> DirtyNotifier(EditorContext& ctx)
{
    return [context = &ctx]() {
        if (context->markSceneDirty) {
            context->markSceneDirty();
        }
    };
}

/// @brief 引数 1 つの宣言を作る。
inline OpParam Param(std::string name, OpParamType type, std::string desc, bool required)
{
    OpParam param;
    param.name     = std::move(name);
    param.type     = type;
    param.desc     = std::move(desc);
    param.required = required;
    return param;
}

/// @brief Undo 対象の編集 Operator に共通の宣言 (種別・履歴名・適用前 command) を作る。
inline EditorOperator MakeMutationOperator(const char* id, const char* label, const char* category, const char* desc,
                                           const char* undoLabel)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = category;
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    return op;
}

} // namespace scene_edit

} // namespace fbzz::editor
