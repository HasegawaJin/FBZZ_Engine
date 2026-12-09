/// @file    AssetMigrationOperators.cpp
/// @brief   旧形式の文書 (.scene / .prefab / .vfx / .terrain / .mat / .meta / .animctrl) の照会と、現行形式への一括移行を Operator として公開する。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note 移行の中身は Engine の MigrateProjectDocuments が持つ。ここは dry-run と適用の 2 つの口を足すだけ。
/// @note 設定ファイル (ProjectSettings.toml / editor_settings.toml) の旧キーは Projects/DevTools/SettingsMigrate が移行する。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include <Core/Util/PathUtil.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Scene/Serialization/ProjectDocumentMigration.hpp>

#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief 一括移行の結果を Operator の応答へ詰める。
OpData ReportToData(const scene::ProjectMigrationReport& report, bool applied)
{
    OpData files = OpData::MakeArray();
    for (const scene::DocumentMigrationEntry& entry : report.entries) {
        OpData row = OpData::MakeObject();
        row.Set("path", OpData(entry.path));
        row.Set("rewritten", OpData(entry.rewritten));
        row.Set("error", OpData(entry.error));
        files.Push(std::move(row));
    }
    OpData data = OpData::MakeObject();
    data.Set("applied", OpData(applied));
    data.Set("scanned", OpData(static_cast<int>(report.scanned)));
    data.Set("needed", OpData(static_cast<int>(report.needed)));
    data.Set("rewritten", OpData(static_cast<int>(report.rewritten)));
    data.Set("failed", OpData(static_cast<int>(report.failed)));
    data.Set("files", std::move(files));
    return data;
}

} // namespace

void RegisterAssetMigrationOperators(OperatorRegistry& registry)
{
    for (const char* action : { "inspect", "apply" }) {
        const std::string name = action;
        const bool apply = name == "apply";

        EditorOperator op;
        op.id = "asset.migrate." + name;
        op.label = op.id;
        op.category = "Asset Maintenance";
        op.kind = apply ? OpKind::Action : OpKind::Query;
        op.desc = "Lists the legacy-format .scene / .prefab / .vfx / .terrain (TOML and binary) / .mat / .meta files under Assets (inspect). apply rewrites them in the current format. "
                  "The legacy extension .animctrl is renamed to .animcontroller together with its .meta. "
                  "Legacy keys are removed during migration, and the loader does not read them.";
        if (apply) {
            op.caution = "Rewrites and renames files (TOML comments are lost). This cannot be undone, so back up to VCS first. "
                         "The open scene keeps its pre-migration content, so reopen it after applying.";
        }
        op.poll = [apply](const OpContext& context, const OpArgs&) {
            return !context.ctx.projectRoot.empty()
                && (!apply || !context.ctx.playMode || context.ctx.playMode->IsInEditor());
        };
        op.exec = [apply](OpContext& context, const OpArgs&) {
            const scene::ProjectMigrationReport report = scene::MigrateProjectDocuments(
                util::path_util::FromUtf8(context.ctx.projectRoot), apply);
            if (apply) {
                context.ctx.requests.Post(request::RefreshAssetBrowser{});
            }
            return OpResult::Data(ReportToData(report, apply));
        };
        registry.Register(std::move(op));
    }
}

} // namespace fbzz::editor
