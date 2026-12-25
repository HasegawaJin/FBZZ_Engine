/// @file    ManagedScriptSettings.cpp
/// @brief   Inspector と AI の C# 設定を同じ個体照合・検証・Undo へ接続する。
/// @author  Hasegawa Jin
/// @date    2026-10-04
#include <Editor/Script/Managed/ManagedScriptSettings.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <Engine/Scene/Scene.hpp>

namespace fbzz::editor {
namespace {
bool EnabledArgs(EditorContext& context, const std::vector<ManagedSettingsTarget>& selection, OpArgs& args)
{
    if (selection.empty()) {
        return false;
    }
    OpData targets = OpData::MakeArray();
    for (const auto& target : selection) {
        if (!context.activeScene || context.activeScene->GetRenderSceneGeneration() != target.sceneLifetime ||
            scene::ManagedScriptRuntime::Instance().GetAppliedGeneration() != target.generation) {
            return false;
        }
        OpData item = OpData::MakeObject();
        item.Set("node", target.objectId);
        item.Set("scriptId", target.scriptId);
        targets.Push(std::move(item));
    }
    args.Set("targets", std::move(targets));
    return true;
}
} // namespace

ManagedScriptEnabledState ReadManagedInspectorEnabled(EditorContext& context, const std::vector<ManagedSettingsTarget>& targets)
{
    ManagedScriptEnabledState state;
    OpArgs args;
    if (!EnabledArgs(context, targets, args)) {
        state.diagnostic = "The Scene or C# generation of the selection changed.";
        return state;
    }
    const auto result = InvokeOperator(context, "script.enabled_status", args);
    if (!result.ok) {
        state.diagnostic = OperatorFailureReason(result);
        return state;
    }
    if (const auto* value = result.data.Find("enabled"); value && value->IsBool()) {
        state.enabled = value->AsBool();
    }
    if (const auto* value = result.data.Find("mixed"); value && value->IsBool()) {
        state.mixed = value->AsBool();
    }
    if (const auto* value = result.data.Find("editable"); value && value->IsBool()) {
        state.editable = value->AsBool();
    }
    if (const auto* value = result.data.Find("diagnostic"); value && value->IsString()) {
        state.diagnostic = value->AsString();
    }
    return state;
}

OpResult ApplyManagedInspectorEnabled(EditorContext& context, const std::vector<ManagedSettingsTarget>& targets, bool enabled)
{
    OpArgs args;
    if (!EnabledArgs(context, targets, args)) {
        return OpResult::Err("STALE_TARGET", "The Scene or C# generation of the selection changed.");
    }
    args.Set("enabled", enabled);
    return InvokeOperator(context, "script.set_enabled", args);
}

OpResult ApplyManagedInspectorBatch(EditorContext& context, const std::vector<ManagedSettingsEdit>& edits)
{
    if (edits.empty()) {
        return OpResult::Err("BAD_TARGET", "The settings selection is empty");
    }
    OpData targets = OpData::MakeArray();
    for (const ManagedSettingsEdit& edit : edits) {
        const auto& target = edit.target;
        if (!context.activeScene || context.activeScene->GetRenderSceneGeneration() != target.sceneLifetime ||
            scene::ManagedScriptRuntime::Instance().GetAppliedGeneration() != target.generation || target.type != edits.front().target.type) {
            return OpResult::Err("STALE_INSPECTOR_DRAFT", "The Scene, type or C# generation of the selection changed");
        }
        OpData selected = OpData::MakeObject();
        selected.Set("ownerGuid", target.objectId);
        selected.Set("savedScriptId", target.savedScriptId);
        selected.Set("scriptId", target.scriptId);
        selected.Set("fields", edit.fields);
        selected.Set("patches", edit.patches);
        selected.Set("referenceMoves", edit.referenceMoves);
        if (!edit.expectedRevision.empty()) {
            selected.Set("expectedRevision", edit.expectedRevision);
        }
        if (edit.editSession) {
            selected.Set("editSession", std::to_string(edit.editSession));
        }
        OpData rebind = OpData::MakeArray();
        for (const auto& path : edit.rebindReferences) {
            rebind.Push(path);
        }
        selected.Set("rebindReferences", std::move(rebind));
        targets.Push(std::move(selected));
    }
    OpData settings = OpData::MakeObject();
    settings.Set("targets", std::move(targets));
    settings.Set("script", edits.front().target.type);
    settings.Set("fields", OpData::MakeObject());
    settings.Set("domain", context.playMode && !context.playMode->IsInEditor() ? "play" : "edit");
    OpArgs preview;
    preview.Set("settings", std::move(settings));
    OpResult prepared = InvokeOperator(context, "script.configure.preview", preview);
    if (!prepared.ok) {
        return prepared;
    }
    const OpData* plan = prepared.data.Find("plan");
    if (!plan || !plan->IsString()) {
        return OpResult::Err("BAD_CONFIGURE_RESULT", "The candidate plan has no ID");
    }
    OpArgs apply;
    apply.Set("plan", plan->AsString());
    return InvokeOperator(context, "script.configure.apply", apply);
}

ManagedSettingsTarget CaptureManagedSettingsTarget(EditorContext& context, scene::GameObject& owner, const scene::ScriptEntry& entry)
{
    ManagedSettingsTarget target;
    if (!context.activeScene || !entry.script) {
        return target;
    }
    target.sceneLifetime = context.activeScene->GetRenderSceneGeneration();
    target.generation = scene::ManagedScriptRuntime::Instance().GetAppliedGeneration();
    target.objectId = owner.instanceId;
    target.scriptId = entry.inspectionId + "/" + entry.script->InspectionId();
    target.savedScriptId = entry.savedScriptId;
    target.type = entry.script->GetTypeName();
    return target;
}

OpResult ApplyManagedInspectorAction(EditorContext& context, const ManagedSettingsTarget& target, std::string_view action)
{
    if (!context.activeScene || context.activeScene->GetRenderSceneGeneration() != target.sceneLifetime
        || scene::ManagedScriptRuntime::Instance().GetAppliedGeneration() != target.generation) {
        return OpResult::Err("STALE_INSPECTOR_DRAFT", "The Scene or C# generation changed. Retake the action");
    }
    OpData selector = OpData::MakeObject();
    selector.Set("id", target.objectId);
    OpData settings = OpData::MakeObject();
    settings.Set("objects", std::move(selector));
    settings.Set("script", target.type);
    settings.Set("scriptId", target.scriptId);
    settings.Set("fields", OpData::MakeObject());
    settings.Set("action", std::string(action));
    OpArgs preview;
    preview.Set("settings", std::move(settings));
    OpResult prepared = InvokeOperator(context, "script.configure.preview", preview);
    if (!prepared.ok) {
        return prepared;
    }
    const OpData* plan = prepared.data.Find("plan");
    if (!plan || !plan->IsString()) {
        return OpResult::Err("BAD_CONFIGURE_RESULT", "Action preview did not return a plan");
    }
    OpArgs apply;
    apply.Set("plan", plan->AsString());
    return InvokeOperator(context, "script.configure.apply", apply);
}
} // namespace fbzz::editor
