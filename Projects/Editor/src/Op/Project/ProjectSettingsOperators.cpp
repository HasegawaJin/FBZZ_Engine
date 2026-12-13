/// @file    ProjectSettingsOperators.cpp
/// @brief   全プロジェクト設定の照会・部分編集・再読込・初期化・保存要求。
/// @author  Hasegawa Jin
/// @date    2026-11-03
#include "SettingsDocument.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Project/ProjectSettingsEditing.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Core/Platform/StartupSplash.hpp>

namespace fbzz::editor {

void RegisterProjectSettingsOperators(OperatorRegistry& registry)
{
    // 保存待ちの変更も含めて試せるよう、ディスクを読み直さず現在の設定を渡す。
    EditorOperator preview;
    preview.id = "project.settings.preview_splash";
    preview.label = "Preview Splash Screen";
    preview.category = "Project Settings";
    preview.desc = "Preview the standalone splash screen with the current project settings.";
    preview.kind = OpKind::Action;
    preview.dialog = OpDialog::NONE;
    preview.poll = [](const OpContext& context, const OpArgs&) {
        return !context.ctx.projectRoot.empty() && context.ctx.projectSettings.splash.enabled;
    };
    preview.exec = [](OpContext& context, const OpArgs&) {
        const ProjectSettings& settings = context.ctx.projectSettings;
        const auto projectRoot = util::path_util::FromUtf8(context.ctx.projectRoot);
        const auto title = util::StringUtils::ToWide(settings.window.title);
        if (!core::StartupSplash::Preview(settings.splash, projectRoot, title)) {
            return OpResult::Err("SPLASH_PREVIEW_FAILED", "Could not open the splash screen preview.");
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(preview));

    for (const char* action : {"inspect", "configure", "reset", "reload", "save"}) {
        EditorOperator op;
        const std::string actionName = action;
        op.id = "project.settings." + actionName;
        op.label = op.id;
        op.category = "Project Settings";
        op.kind = actionName == "inspect" ? OpKind::Query : actionName == "save" ? OpKind::Action : OpKind::Mutation;
        op.desc = "Queries and partially changes all project settings by settings key. configure/reset/reload support Undo. Check save completion with saveState in inspect.";
        if (actionName == "configure") {
            OpParam patch;
            patch.name = "settings";
            patch.type = OpParamType::Data;
            patch.desc = "A partial settings object as returned by inspect. Arrays are replaced entirely, and unknown keys, type mismatches and out-of-range values are rejected atomically.";
            op.params.push_back(std::move(patch));
        }
        op.poll = [](const OpContext& context, const OpArgs&) { return !context.ctx.projectRoot.empty(); };
        op.exec = [actionName](OpContext& context, const OpArgs& args) {
            EditorContext& ctx = context.ctx;
            if (actionName == "save") {
                if (ctx.projectSettingsPath.empty()) {
                    return OpResult::Err("NO_SETTINGS_PATH", "There is no save location for the project settings.");
                }
                ctx.requests.Post(request::SaveProjectSettings{});
            } else if (actionName != "inspect") {
                const ProjectSettings before = ctx.projectSettings;
                ProjectSettings after = before;
                if (actionName == "reset") {
                    after = ProjectSettings::Default();
                } else {
                    std::string text;
                    if (actionName == "reload") {
                        if (!util::file_io::ReadText(ctx.projectSettingsPath, text)) {
                            return OpResult::Err("SETTINGS_READ_FAILED", "Cannot read the project settings.");
                        }
                    } else {
                        const OpData* patch = args.GetData("settings");
                        if (!patch || !settingsdocument::Patch(before.ToToml(), *patch, text)) {
                            return OpResult::Err("BAD_ARG", "settings contains an unknown key or an invalid type.");
                        }
                    }
                    if (!after.LoadFromToml(text)) {
                        return OpResult::Err("BAD_ARG", "Cannot parse the settings.");
                    }
                    if (actionName == "configure" && !settingsdocument::Preserves(after.ToToml(), *args.GetData("settings"))) {
                        return OpResult::Err("BAD_ARG", "A setting value is out of range or is not accepted by the loader.");
                    }
                }
                OpResult result;
                result.command = CommitProjectSettingsEdit(ctx, before, after);
                result.noChange = !result.command;
                result.data = settingsdocument::Inspect(ctx.projectSettings.ToToml());
                return result;
            }
            OpData data = OpData::MakeObject();
            data.Set("path", OpData(ctx.projectSettingsPath));
            data.Set("settings", settingsdocument::Inspect(ctx.projectSettings.ToToml()));
            data.Set("saveState", OpData(ctx.requests.Has<request::SaveProjectSettings>() ? "pending"
                : ctx.projectSettingsSaveState == EditorContext::SettingsSaveState::Failed ? "failed"
                : ctx.projectSettingsSaveState == EditorContext::SettingsSaveState::Pending ? "pending" : "saved"));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
