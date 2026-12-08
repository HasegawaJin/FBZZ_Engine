/// @file    SceneCameraOperators.cpp
/// @brief   Scene View カメラの位置と向きを指定する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの viewport.camera は、かつてハンドラーの中に実体を持っていた。カメラの操作はここへ寄せ、バスは引数を渡して呼ぶだけにする。
/// @note カメラは編集内容ではないので Undo には載らない。
/// @see Docs/design/editor-operator-model.md
#include "SceneCameraOperatorsInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Graphics/Frame/View/Camera.hpp>

#include <string>

namespace fbzz::editor {

namespace {

/// @brief 応答に載せる 3 成分の配列。
OpData VectorData(const math::Vector3& value)
{
    OpData array = OpData::MakeArray();
    array.Push(OpData(value.x));
    array.Push(OpData(value.y));
    array.Push(OpData(value.z));
    return array;
}

/// @brief viewport.set_camera。position へ動かし、lookAt か targetId の位置を向く。
/// @note dryRun は検証だけして、カメラには触れない。
OpResult SetSceneCamera(OpContext& context, const OpArgs& args)
{
    EditorContext& ctx = context.ctx;
    if (ctx.editorCamera == nullptr) {
        return OpResult::Err("NO_CAMERA", "Scene View カメラが未設定です");
    }
    const bool hasPosition = args.Has("position");
    const math::Vector3 position = args.GetVec3("position");
    bool hasLookAt = args.Has("lookAt");
    math::Vector3 lookAt = args.GetVec3("lookAt");
    const std::string targetId = args.GetString("targetId");
    if (!targetId.empty()) {
        scene::GameObject* target = ctx.activeScene != nullptr ? ctx.activeScene->FindByGuid(targetId) : nullptr;
        if (target == nullptr) {
            return OpResult::Err("NODE_NOT_FOUND", "targetId が見つかりません: " + targetId);
        }
        lookAt = target->transform.worldPosition;
        hasLookAt = true;
    }
    if (!hasPosition && !hasLookAt) {
        return OpResult::Err("BAD_ARG", "position / lookAt / targetId のいずれかが必要です");
    }
    OpResult result;
    if (args.GetBool("dryRun")) {
        result.data.Set("dryRun", OpData(true));
        result.data.Set("would", OpData("viewport.camera"));
        return result;
    }
    if (hasPosition) {
        ctx.editorCamera->m_position = position;
    }
    if (hasLookAt) {
        ctx.editorCamera->LookAt(lookAt);
    }
    result.data.Set("position", VectorData(ctx.editorCamera->m_position));
    result.data.Set("forward", VectorData(ctx.editorCamera->GetForward()));
    if (hasLookAt) {
        result.data.Set("lookAt", VectorData(lookAt));
    }
    return result;
}

} // namespace

void RegisterSceneCameraOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id = "viewport.set_camera";
    op.label = "Set Scene View Camera";
    op.category = "Viewport";
    op.desc = "Scene View カメラを position へ動かし、lookAt か targetId (GameObject) の位置を向かせる。いずれか 1 つは必要。";
    op.kind = OpKind::Action;
    op.dialog = OpDialog::NONE;

    const auto optional = [](const char* name, OpParamType type, const char* description) {
        OpParam param;
        param.name = name;
        param.type = type;
        param.desc = description;
        param.required = false;
        return param;
    };
    op.params = {
        optional("position", OpParamType::Vec3, "カメラのワールド座標 [x,y,z]"),
        optional("lookAt", OpParamType::Vec3, "向く先のワールド座標 [x,y,z]"),
        optional("targetId", OpParamType::String, "向く先の GameObject の instanceId。lookAt より優先する"),
        optional("dryRun", OpParamType::Bool, "カメラを動かさず検証だけ返す (AI バスの dryRun)"),
    };
    op.exec = SetSceneCamera;
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
