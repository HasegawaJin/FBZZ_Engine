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
        op.desc = "Assets 配下の旧形式の .scene / .prefab / .vfx / .terrain (TOML・バイナリ) / .mat / .meta を一覧する (inspect)。applyは現行形式で書き直す。"
                  "旧拡張子 .animctrl は .meta ごと .animcontroller へ改名する。"
                  "旧キーは移行時に取り除かれ、読み込み側は旧キーを読まない。";
        if (apply) {
            op.caution = "ファイルを書き換える・改名する (TOML コメントは失われる)。Undo できないので、先に VCS へ退避すること。"
                         "開いているシーンは移行前の内容のままなので、適用後に開き直す。";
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
