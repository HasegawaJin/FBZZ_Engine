/// @file    SceneFileOperators.cpp
/// @brief   シーンファイルを開く・保存する Operator (scene.open / scene.save) の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの scene.open / scene.save が持っていた検証 (projectRoot 配下・拡張子・Play 中・未保存) をここへ寄せた。ダイアログ経路と同じ ID の 1 つの Operator が持つ。
#include "SceneFileOperators.hpp"

#include "Op/Asset/ProjectFileResolve.hpp"

#include <Core/Util/PathUtil.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>

#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace fbzz::editor {

namespace {

/// @brief ダイアログを介さず、引数で明示された経路か。
bool IsImmediate(const OpArgs& args)
{
    return args.Has("path") || args.GetBool("immediate") || args.GetBool("dryRun");
}

OpParam ImmediateParam()
{
    OpParam param;
    param.name         = "immediate";
    param.type         = OpParamType::Bool;
    param.desc         = "When true, runs directly without opening a dialog even if path is not given (for the AI bus)";
    param.required     = false;
    param.defaultValue = false;
    return param;
}

/// @brief AI バスの dryRun 用。検証だけを行い、状態を変えずに予告を返す。
OpParam DryRunParam()
{
    OpParam param;
    param.name         = "dryRun";
    param.type         = OpParamType::Bool;
    param.desc         = "When true, only validates and returns a preview without changing the scene or files (for the AI bus)";
    param.required     = false;
    param.defaultValue = false;
    return param;
}

OpParam DiscardUnsavedParam()
{
    OpParam param;
    param.name         = "discardUnsaved";
    param.type         = OpParamType::Bool;
    param.desc         = "Discards unsaved changes and opens. Used only on the path-given route";
    param.required     = false;
    param.defaultValue = false;
    return param;
}

OpParam PathParam(const char* desc)
{
    OpParam param;
    param.name     = "path";
    param.type     = OpParamType::String;
    param.desc     = desc;
    param.required = false;
    return param;
}

/// @brief 指定パスのシーンを、確認ダイアログなしで開く。
/// @note 未保存変更は discardUnsaved を明示しない限り拒否する。確認モーダルを開くと人が操作するまでバスの drain が止まるため。
OpResult OpenSceneImmediate(OpContext& c, const OpArgs& args)
{
    EditorContext& ctx = c.ctx;
    if (!ctx.openScenePathImmediate) {
        return OpResult::Err("NO_HOST", "The scene open feature is not connected");
    }
    if (ctx.InPrefabEditMode()) {
        return OpResult::Err("PREFAB_EDIT_MODE", "Cannot switch scenes while in Prefab edit mode");
    }
    if (ctx.playMode != nullptr && !ctx.playMode->IsInEditor()) {
        return OpResult::Err("INVALID_PLAY_STATE", "Cannot switch scenes during Play. Run play_control stop first");
    }

    const std::string requested = args.GetString("path");
    if (requested.empty()) {
        return OpResult::Err("BAD_ARG", "path is required");
    }
    std::filesystem::path absolute;
    std::string relative;
    if (!ResolveProjectFile(ctx, requested, absolute, relative)) {
        return OpResult::Err("BAD_PATH", "Specify path under projectRoot: " + requested);
    }
    if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(absolute.extension())) != asset::AssetKind::Scene) {
        return OpResult::Err("BAD_PATH", "Specify a .scene: " + relative);
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(absolute, ec)) {
        return OpResult::Err("SCENE_NOT_FOUND", "Scene not found: " + relative);
    }

    const bool discardUnsaved = args.GetBool("discardUnsaved");
    if (ctx.sceneDirty && !discardUnsaved) {
        return OpResult::Err("SCENE_DIRTY",
            "There are unsaved changes. Save with scene_save or specify discardUnsaved=true");
    }

    if (args.GetBool("dryRun")) {
        OpResult preview;
        preview.data.Set("dryRun", true);
        preview.data.Set("would", std::string("scene.open"));
        preview.data.Set("path", relative);
        preview.data.Set("wouldDiscard", ctx.sceneDirty);
        return preview;
    }

    if (!ctx.openScenePathImmediate(absolute.generic_string())) {
        return OpResult::Err("OPEN_FAILED", "Failed to load the scene: " + relative);
    }

    OpResult result;
    result.data.Set("opened", relative);
    result.data.Set("discarded", discardUnsaved);
    // 開き直すと Undo スタックは破棄される (別シーンの EntityID を持つコマンドは復元できない)。
    result.data.Set("undoCleared", true);
    return result;
}

/// @brief 現在のシーンを、確認ダイアログなしで保存する。
/// @note path 省略で上書き、指定で別名保存 (以降のカレントもそのパスになる)。
OpResult SaveSceneImmediate(OpContext& c, const OpArgs& args)
{
    EditorContext& ctx = c.ctx;
    if (!ctx.saveScenePathImmediate) {
        return OpResult::Err("NO_HOST", "The scene save feature is not connected");
    }
    if (ctx.InPrefabEditMode()) {
        return OpResult::Err("PREFAB_EDIT_MODE", "Cannot save the scene while in Prefab edit mode");
    }
    // Play 中に保存すると、走っているシーン (遷移後は別ファイルの中身) を currentScenePath へ書き込んでしまう。
    if (ctx.playMode != nullptr && !ctx.playMode->IsInEditor()) {
        return OpResult::Err("INVALID_PLAY_STATE", "Cannot save the scene during Play. Run play_control stop first");
    }

    const std::string requested = args.GetString("path");
    std::string relative;
    std::string absolute;
    if (!requested.empty()) {
        std::filesystem::path resolved;
        if (!ResolveProjectFile(ctx, requested, resolved, relative)) {
            return OpResult::Err("BAD_PATH", "Specify path under projectRoot: " + requested);
        }
        if (asset::ClassifyAssetExtension(util::path_util::ToUtf8(resolved.extension())) != asset::AssetKind::Scene) {
            return OpResult::Err("BAD_PATH", "Specify a .scene: " + relative);
        }
        absolute = resolved.generic_string();
    } else if (ctx.currentScenePath.empty()) {
        // 名前の決定は設計判断なので機械的に埋めない。AI に明示させる。
        return OpResult::Err("NO_SCENE_PATH", "The current scene has never been saved. Specify path");
    }

    if (args.GetBool("dryRun")) {
        OpResult preview;
        preview.data.Set("dryRun", true);
        preview.data.Set("would", std::string("scene.save"));
        preview.data.Set("path", relative.empty() ? ctx.currentScenePath : relative);
        return preview;
    }

    if (!ctx.saveScenePathImmediate(absolute)) {
        return OpResult::Err("SAVE_FAILED", "Failed to save the scene");
    }

    OpResult result;
    result.data.Set("saved", relative.empty() ? ctx.currentScenePath : relative);
    result.data.Set("dirty", ctx.sceneDirty);
    return result;
}

} // namespace

EditorOperator MakeSceneOpenOperator(std::function<void()> openDialog)
{
    EditorOperator op;
    op.id       = "scene.open";
    op.label    = "Open Scene...";
    op.category = "File";
    op.desc     = "Opens a scene. When path is omitted, opens from a file dialog (asking for confirmation if there are unsaved changes),"
                  "and when path is given, opens without a dialog (unsaved changes are rejected unless discardUnsaved=true is explicit).";
    op.caution  = "Reopening discards the Undo history.";
    op.kind     = OpKind::Action;
    op.dialog   = OpDialog::REQUIRED;
    op.params   = {
        PathParam("Path of the .scene to open (relative to projectRoot). Chosen from a dialog when omitted"),
        DiscardUnsavedParam(),
        ImmediateParam(),
        DryRunParam(),
    };

    // 直接実行は失敗の理由を exec が返す (NOT_AVAILABLE で原因が隠れないよう poll を通す)。ダイアログ経路は Prefab 編集中を禁じる。
    op.poll = [](const OpContext& c, const OpArgs& args) {
        return IsImmediate(args) || (c.ctx.activeScene != nullptr && !c.ctx.InPrefabEditMode());
    };
    op.exec = [openDialog = std::move(openDialog)](OpContext& c, const OpArgs& args) -> OpResult {
        if (IsImmediate(args)) {
            return OpenSceneImmediate(c, args);
        }
        if (!openDialog) {
            return OpResult::Err("NO_HOST", "The feature to open a scene from a dialog is not connected");
        }
        openDialog();
        return OpResult::Ok();
    };
    return op;
}

EditorOperator MakeSceneSaveOperator(std::function<OpResult()> saveInteractive)
{
    EditorOperator op;
    op.id       = "scene.save";
    op.label    = "Save";
    op.category = "File";
    op.desc     = "Saves the current scene and unsaved assets (saves the Prefab being edited during Prefab editing)."
                  "When path is given, writes the scene to that path without a dialog or bulk asset save (save as; a direct run without path overwrites the current destination).";
    op.kind     = OpKind::Action;
    op.dialog   = OpDialog::POSSIBLE;
    op.params   = {
        PathParam("Destination .scene path (relative to projectRoot). Defaults to the current destination when omitted"),
        ImmediateParam(),
        DryRunParam(),
    };

    op.poll = [](const OpContext& c, const OpArgs& args) {
        return IsImmediate(args) || c.ctx.activeScene != nullptr;
    };
    op.exec = [saveInteractive = std::move(saveInteractive)](OpContext& c, const OpArgs& args) -> OpResult {
        if (IsImmediate(args)) {
            return SaveSceneImmediate(c, args);
        }
        if (!saveInteractive) {
            return OpResult::Err("NO_HOST", "The scene save feature is not connected");
        }
        return saveInteractive();
    };
    return op;
}

void RegisterSceneFileOperators(OperatorRegistry& registry)
{
    registry.Register(MakeSceneOpenOperator({}));
    registry.Register(MakeSceneSaveOperator({}));
}

} // namespace fbzz::editor
