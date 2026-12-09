/// @file    DeveloperOperators.cpp
/// @brief   開発者モードの切り替えと、開発者モードでだけ使える操作。
/// @author  Hasegawa Jin
/// @date    2026-09-19
/// @note 開発者モードの判定は Engine の DeveloperMode が正本。エディターは設定の保存だけを受け持つ。
/// @see Docs/design/developer-mode.md
#include <Editor/Op/OperatorGroups.hpp>

#include <Engine/Core/Diagnostics/CrashHandler.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>

#include <string>

namespace fbzz::editor {

void RegisterDeveloperOperators(OperatorRegistry& registry)
{
    {
        EditorOperator op;
        op.id       = "developer.toggle_mode";
        op.label    = "Developer Mode";
        op.category = "Developer";
        op.desc     = "Shows operations for engine developers (such as crashing on purpose). Saved as a setting.";
        op.kind     = OpKind::Action;

        OpParam enabled;
        enabled.name     = "enabled";
        enabled.type     = OpParamType::Bool;
        enabled.desc     = "Toggles the current value when omitted";
        enabled.required = false;
        op.params = { enabled };

        op.checked = [](const OpContext&, const OpArgs&) { return core::DeveloperMode::IsEnabled(); };
        op.exec = [](OpContext&, const OpArgs& args) -> OpResult {
            const bool next = args.Has("enabled") ? args.GetBool("enabled") : !core::DeveloperMode::IsEnabled();
            if (!next && core::DeveloperMode::IsForcedByLaunch())
                return OpResult::Err("FORCED_BY_LAUNCH",
                                     "Cannot be turned off in this session because it was started with --developer or FBZZ_DEVELOPER_MODE=1.");
            core::DeveloperMode::SetPreference(next);
            OpResult result;
            result.message = next ? "Developer mode enabled" : "Developer mode disabled";
            return result;
        };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id       = "developer.crash";
        op.label    = "Crash";
        op.category = "Developer";
        op.desc     = "Crashes the editor in the specified way to verify the crash report intake (Saved/Crashes)."
                      "Only report writes a report without crashing. The intake is bypassed when a debugger is attached.";
        op.caution  = "Except for report, the editor exits immediately and unsaved changes are lost.";
        op.kind     = OpKind::Action;

        OpParam kind;
        kind.name       = "kind";
        kind.type       = OpParamType::String;
        kind.desc       = "How to crash";
        kind.enumValues = core::CrashHandler::TriggerNames();
        op.params = { kind };

        op.poll = [](const OpContext&, const OpArgs&) {
            return core::DeveloperMode::IsEnabled() && core::CrashHandler::IsInstalled();
        };
        op.exec = [](OpContext&, const OpArgs& args) -> OpResult {
            core::CrashTrigger trigger = core::CrashTrigger::Report;
            if (!core::CrashHandler::ParseTrigger(args.GetString("kind"), trigger)) {
                return OpResult::Err("BAD_ARG", "kind is invalid.");
            }
            if (!core::CrashHandler::Trigger(trigger)) {
                return OpResult::Err("NOT_WRITTEN", "Could not write the report. Check the log.");
            }
            OpResult result;
            result.message = "Wrote the report to Saved/Crashes";
            return result;
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
