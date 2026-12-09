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
#include "Op/OperatorSupport.hpp"

#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

/// @name 登録関数
/// @{

/// @brief node.delete / node.duplicate / node.reparent / transform.set を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterNodeEditOperators(OperatorRegistry& registry);

/// @brief prefab.create / prefab.apply / prefab.revert / prefab.instantiate_asset を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterPrefabEditOperators(OperatorRegistry& registry);

/// @brief component.add / component.remove / component.set_field を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterComponentEditOperators(OperatorRegistry& registry);

/// @brief material.assign / material.set_override / material.asset.set_shader を登録する。
/// @param[in,out] registry 登録先のレジストリー。
void RegisterMaterialEditOperators(OperatorRegistry& registry);

/// @}

/// @brief シーン編集 Operator が共有する診断・引数宣言の補助。
namespace scene_edit {

/// @brief アクティブシーンが無いときの失敗。
inline OpResult NoScene()
{
    return OpResult::Err("NO_SCENE", "There is no active scene");
}

/// @brief 対象の GameObject が無いときの失敗。
/// @param[in] nodeId 見つからなかった NodeId。
/// @return NODE_NOT_FOUND の失敗結果。
inline OpResult NodeNotFound(const std::string& nodeId)
{
    return OpResult::Err("NODE_NOT_FOUND", "NodeId not found: " + nodeId);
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
/// @param[in] name 引数名。
/// @param[in] type 引数の型。
/// @param[in] desc 引数の説明文。
/// @param[in] required 必須なら true。
/// @return 組み立てた引数宣言。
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
/// @param[in] id Operator ID。
/// @param[in] label 表示名。
/// @param[in] category 分類名。
/// @param[in] desc 説明文。
/// @param[in] undoLabel Undo 履歴に出す名前。
/// @return 宣言を埋めた EditorOperator。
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
