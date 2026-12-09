/// @file    ScriptResumeOperators.cpp
/// @brief   C# 個体の有効状態・停止理由・明示復帰を Inspector・AI 共通操作として提供する。
/// @author  Hasegawa Jin
/// @date    2026-10-05
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptAdapter.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptComponent.hpp>
#include <algorithm>
#include <unordered_set>

namespace fbzz::editor {
namespace {
scene::ManagedScriptAdapter* Resolve(const EditorContext& ctx, const OpArgs& args, bool requireIdle = true)
{
    if (!ctx.activeScene || (requireIdle && (ctx.managedBuildBusy || !scene::ManagedScriptRuntime::Instance().IsDispatchIdle()))) {
        return nullptr;
    }
    auto* owner = ctx.activeScene->FindByGuid(args.GetString("node"));
    auto* component = owner ? owner->GetComponent<scene::ScriptComponent>() : nullptr;
    if (!component) {
        return nullptr;
    }
    const std::string scriptId = args.GetString("scriptId");
    for (const auto& entry : component->scripts)
        if (entry.script && !entry.m_pendingRemoval && entry.inspectionId + "/" + entry.script->InspectionId() == scriptId) {
            return scene::ManagedScriptRuntime::Instance().FindAdapter(entry.script.get());
        }
    return nullptr;
}

OpData Status(const scene::ManagedScriptAdapter& adapter, const std::string& scriptId)
{
    OpData data = OpData::MakeObject();
    data.Set("scriptId", scriptId);
    data.Set("type", std::string(adapter.GetTypeName()));
    data.Set("faulted", adapter.IsRuntimeFaulted());
    data.Set("requirementsBlocked", adapter.RequirementsBlocked());
    data.Set("enabled", adapter.enabled);
    data.Set("diagnostic", adapter.FaultDiagnostic());
    data.Set("resumeDiagnostic", adapter.ResumeDiagnostic());
    return data;
}

struct EnabledTarget {
    OpArgs address; ///< 対象のスクリプトを指す引数。
    uint64_t generation = 0; ///< 対象のシーン世代。
    uint64_t instance = 0; ///< スクリプトのインスタンス ID。
    bool before = true; ///< 変更前の有効状態。
};

std::string EnabledContextReason(const EditorContext& context)
{
    if (!context.activeScene) {
        return "No Scene is open.";
    }
    if (context.managedBuildBusy) {
        return "C# scripts are being built. You can switch after it finishes.";
    }
    if (!scene::ManagedScriptRuntime::Instance().IsDispatchIdle()) {
        return "C# is processing. Wait until it finishes.";
    }
    if (!context.undoStack || !context.undoStack->IsRecordingEnabled()) {
        return "Cannot switch because the history cannot be updated.";
    }
    if (context.playMode) {
        if (context.playMode->HasPendingRestore()) {
            return "Play is stopping.";
        }
        if (!context.playMode->IsInEditor() &&
            (!context.playMode->CanEditTemporaryScene(context.activeScene) || context.undoStack != context.playMode->TemporaryUndo())) {
            return "The edit target during Play is not available.";
        }
    }
    return {};
}

bool ReadEnabledTargets(const EditorContext& context, const OpArgs& args,
    std::vector<EnabledTarget>& targets, std::string& reason)
{
    std::vector<OpArgs> addresses;
    if (const OpData* batch = args.GetData("targets")) {
        if (args.Has("node") || args.Has("scriptId") || !batch->IsArray() || batch->AsArray().empty()) {
            reason = "Specify either a single target or a non-empty list.";
            return false;
        }
        for (const OpData& item : batch->AsArray()) {
            const OpData* node = item.Find("node"), *script = item.Find("scriptId");
            if (!node || !node->IsString() || !script || !script->IsString()) {
                reason = "Specify the owner and the Script instance of the target.";
                return false;
            }
            OpArgs address;
            address.Set("node", node->AsString());
            address.Set("scriptId", script->AsString());
            addresses.push_back(std::move(address));
        }
    } else {
        addresses.push_back(args);
    }
    std::unordered_set<std::string> unique;
    for (const auto& address : addresses) {
        auto* adapter = Resolve(context, address, false);
        if (!adapter) {
            reason = "The target C# Script was deleted or regenerated.";
            return false;
        }
        const std::string identity = address.GetString("node") + '/' + address.GetString("scriptId");
        if (!unique.insert(identity).second) {
            reason = "The same Script instance is duplicated.";
            return false;
        }
        targets.push_back({address, adapter->Generation(), adapter->InstanceId(), adapter->enabled});
    }
    return true;
}

std::string EnabledTargetReason(const EditorContext& context, const std::vector<EnabledTarget>& targets, bool enabled)
{
    if (auto reason = EnabledContextReason(context); !reason.empty()) {
        return reason;
    }
    for (const auto& target : targets) {
        auto* adapter = Resolve(context, target.address);
        if (!adapter) {
            return "The target C# Script was deleted or regenerated.";
        }
        if (enabled && (adapter->IsRuntimeFaulted() || adapter->RequirementsBlocked())) {
            return "Fix the cause of the stop, then resume with 'Revalidate and Resume'.";
        }
    }
    return {};
}

/// @note 全対象の Scene・コード世代・個体・変更前値を照合してから一括公開し、一回の Undo に記録する。
bool ApplyEnabled(EditorContext& context, const std::vector<EnabledTarget>& targets, uint64_t lifetime,
    bool temporary, bool enabled, bool undo, std::string& reason)
{
    const bool currentTemporary = context.playMode && !context.playMode->IsInEditor();
    if (!context.activeScene || context.activeScene->GetRenderSceneGeneration() != lifetime ||
        temporary != currentTemporary) {
        reason = "The Scene or history of the enabled-state edit target changed.";
        return false;
    }
    reason = EnabledContextReason(context);
    if (!reason.empty()) {
        return false;
    }
    std::vector<scene::ManagedScriptAdapter*> adapters;
    for (const auto& target : targets) {
        auto* adapter = Resolve(context, target.address);
        if (!adapter || adapter->Generation() != target.generation || adapter->InstanceId() != target.instance) {
            reason = "The C# Script instance of the enabled-state edit target changed.";
            return false;
        }
        const bool value = undo ? target.before : enabled;
        if (value && (adapter->IsRuntimeFaulted() || adapter->RequirementsBlocked())) {
            reason = "Fix the cause of the stop, revalidate, then resume.";
            return false;
        }
        if (adapter->enabled != (undo ? enabled : target.before)) {
            reason = "The enabled state of the C# Script was changed by another operation.";
            return false;
        }
        adapters.push_back(adapter);
    }
    // 通知は次 Tick の共通 SynchronizeEnabledState に任せ、設定操作中に user callback を実行しない。
    for (size_t index = 0; index < targets.size(); ++index)
        adapters[index]->enabled = undo ? targets[index].before : enabled;
    if (temporary) {
        context.playMode->MarkTemporarySettingsChanged();
    } else {
        context.sceneDirty = true;
        if (context.markSceneDirty) {
            context.markSceneDirty();
        }
    }
    reason.clear();
    return true;
}
} // namespace

void RegisterScriptResumeOperators(OperatorRegistry& registry)
{
    const std::vector<OpParam> target = {{"node", OpParamType::NodeId, "GUID of the owner"},
        {"scriptId", OpParamType::String, "Inspection ID of the target Script"}};
    EditorOperator status;
    status.id = "script.status";
    status.label = "C# Script run state";
    status.category = "Inspector";
    status.desc = "Gets the stopped state, the first error reason and the enabled state.";
    status.kind = OpKind::Query;
    status.params = target;
    status.poll = [](const OpContext& c, const OpArgs& args) { return Resolve(c.ctx, args) != nullptr; };
    status.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        auto* adapter = Resolve(c.ctx, args);
        return adapter ? OpResult::Data(Status(*adapter, args.GetString("scriptId"))) : OpResult::Err("STALE_TARGET", "The target C# Script was not found.");
    };
    registry.Register(std::move(status));

    std::vector<OpParam> enabledTargets = target;
    for (auto& parameter : enabledTargets) {
        parameter.required = false;
    }
    enabledTargets.push_back({"targets", OpParamType::Data, "List of owners and Script instances", false});
    EditorOperator enabledStatus;
    enabledStatus.id = "script.enabled_status";
    enabledStatus.label = "C# Script enabled state and whether it can be switched";
    enabledStatus.category = "Inspector";
    enabledStatus.kind = OpKind::Query;
    enabledStatus.params = enabledTargets;
    enabledStatus.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        std::vector<EnabledTarget> targets;
        std::string reason;
        if (!ReadEnabledTargets(context.ctx, args, targets, reason)) {
            return OpResult::Err("STALE_TARGET", reason);
        }
        const bool value = targets.front().before;
        const bool mixed = std::any_of(targets.begin(), targets.end(), [value](const auto& item) { return item.before != value; });
        reason = EnabledTargetReason(context.ctx, targets, mixed || !value);
        OpData data = OpData::MakeObject();
        data.Set("enabled", value);
        data.Set("mixed", mixed);
        data.Set("editable", reason.empty());
        data.Set("diagnostic", reason);
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(enabledStatus));

    EditorOperator enabled;
    enabled.id = "script.set_enabled";
    enabled.label = "Change the enabled state of a C# Script";
    enabled.category = "Inspector";
    enabled.desc = "Changes the common enable/disable check and records it in the Edit or Play history.";
    enabled.kind = OpKind::Mutation;
    enabled.undoLabel = "Change Script Enabled";
    enabled.params = enabledTargets;
    enabled.params.push_back({"enabled", OpParamType::Bool, "Enabled state of the Script"});
    enabled.poll = [](const OpContext& context, const OpArgs& args) {
        std::vector<EnabledTarget> targets;
        std::string reason;
        return ReadEnabledTargets(context.ctx, args, targets, reason) && EnabledTargetReason(context.ctx, targets, args.GetBool("enabled")).empty();
    };
    enabled.checked = [](const OpContext& context, const OpArgs& args) {
        std::vector<EnabledTarget> targets;
        std::string reason;
        return ReadEnabledTargets(context.ctx, args, targets, reason) &&
               std::all_of(targets.begin(), targets.end(), [](const auto& target) { return target.before; });
    };
    enabled.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        std::vector<EnabledTarget> targets;
        std::string reason;
        if (!ReadEnabledTargets(context.ctx, args, targets, reason)) {
            return OpResult::Err("STALE_TARGET", reason);
        }
        const bool after = args.GetBool("enabled");
        std::erase_if(targets, [after](const auto& item) { return item.before == after; });
        OpResult result = OpResult::Data(OpData::MakeObject());
        result.data.Set("enabled", after);
        if (targets.empty()) {
            result.noChange = true;
            return result;
        }
        const uint64_t lifetime = context.ctx.activeScene->GetRenderSceneGeneration();
        const bool temporary = context.ctx.playMode && !context.ctx.playMode->IsInEditor();
        const auto apply = [&ctx = context.ctx, targets = std::move(targets), lifetime, temporary, after](
            bool undo, std::string& reason) {
            return ApplyEnabled(ctx, targets, lifetime, temporary, after, undo, reason);
        };
        if (!apply(false, reason)) {
            return OpResult::Err("ENABLED_CONFLICT", reason);
        }
        result.command = std::make_unique<CheckedLambdaCommand>("Change Script Enabled", [apply](std::string& reason) { return apply(false, reason); }, [apply](std::string& reason) { return apply(true, reason); });
        return result;
    };
    registry.Register(std::move(enabled));

    EditorOperator resume;
    resume.id = "script.resume";
    resume.label = "Resume C# Script";
    resume.category = "Inspector";
    resume.desc = "Revalidates the required settings, clears the stop, and retries from the next Tick while keeping the Awake and Start that already succeeded.";
    resume.caution = "Cleared jobs are not restored; subscriptions are rebuilt by Connect of the enabled instances. If the same cause remains after resuming, it stops again.";
    resume.kind = OpKind::Action;
    resume.params = target;
    resume.params.push_back({"enabled", OpParamType::Bool, "Enabled state after resuming", false, true});
    resume.poll = [](const OpContext& c, const OpArgs& args) {
        auto* adapter = Resolve(c.ctx, args);
        return adapter && (adapter->IsRuntimeFaulted() || adapter->RequirementsBlocked());
    };
    resume.exec = [](OpContext& c, const OpArgs& args) -> OpResult {
        auto* adapter = Resolve(c.ctx, args);
        if (!adapter) {
            return OpResult::Err("STALE_TARGET", "The target C# Script was not found.");
        }
        auto& runtime = scene::ManagedScriptRuntime::Instance();
        if (!runtime.Resume(*adapter, args.GetBool("enabled", true))) {
            return OpResult::Err("RESUME_REJECTED", runtime.LastDiagnostic());
        }
        return OpResult::Data(Status(*adapter, args.GetString("scriptId")));
    };
    registry.Register(std::move(resume));
}
} // namespace fbzz::editor
