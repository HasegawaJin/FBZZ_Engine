/// @file    SceneFileOperators.cpp
/// @brief   シーンファイルを開く・保存する Operator (scene.open / scene.save) の実装。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの scene.open / scene.save が持っていた検証 (projectRoot 配下・拡張子・Play 中・未保存) をここへ寄せた。ダイアログ経路と同じ ID の 1 つの Operator が持つ。
#include "SceneFileOperators.hpp"

#include "Op/Asset/ProjectFileResolve.hpp"

#include <Core/Util/FileSystem.hpp>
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
    param.desc         = "true なら path を渡さなくてもダイアログを開かず直接実行する (AI バス用)";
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
    param.desc         = "true なら検証だけを行い、シーンもファイルも変えず予告を返す (AI バス用)";
    param.required     = false;
    param.defaultValue = false;
    return param;
}

OpParam DiscardUnsavedParam()
{
    OpParam param;
    param.name         = "discardUnsaved";
    param.type         = OpParamType::Bool;
    param.desc         = "未保存の変更を捨てて開く。path を渡す経路でだけ使う";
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
        return OpResult::Err("NO_HOST", "シーンを開く機能が未接続です");
    }
    if (ctx.InPrefabEditMode()) {
        return OpResult::Err("PREFAB_EDIT_MODE", "Prefab 編集モード中はシーンを切り替えられません");
    }
    if (ctx.playMode != nullptr && !ctx.playMode->IsInEditor()) {
        return OpResult::Err("INVALID_PLAY_STATE", "Play 中はシーンを切り替えられません。先に play_control stop を実行してください");
    }

    const std::string requested = args.GetString("path");
    if (requested.empty()) {
        return OpResult::Err("BAD_ARG", "path が必要です");
    }
    std::filesystem::path absolute;
    std::string relative;
    if (!ResolveProjectAssetFile(ctx, requested, absolute, relative)) {
        return OpResult::Err("BAD_PATH", "path は projectRoot 配下で指定してください: " + requested);
    }
    if (asset::ClassifyAssetExtension(util::FileSystem::PathToUtf8(absolute.extension())) != asset::AssetKind::Scene) {
        return OpResult::Err("BAD_PATH", ".scene を指定してください: " + relative);
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(absolute, ec)) {
        return OpResult::Err("SCENE_NOT_FOUND", "シーンが見つかりません: " + relative);
    }

    const bool discardUnsaved = args.GetBool("discardUnsaved");
    if (ctx.sceneDirty && !discardUnsaved) {
        return OpResult::Err("SCENE_DIRTY",
            "未保存の変更があります。scene_save で保存するか discardUnsaved=true を指定してください");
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
        return OpResult::Err("OPEN_FAILED", "シーンの読み込みに失敗しました: " + relative);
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
        return OpResult::Err("NO_HOST", "シーン保存機能が未接続です");
    }
    if (ctx.InPrefabEditMode()) {
        return OpResult::Err("PREFAB_EDIT_MODE", "Prefab 編集モード中はシーンを保存できません");
    }
    // Play 中に保存すると、走っているシーン (遷移後は別ファイルの中身) を currentScenePath へ書き込んでしまう。
    if (ctx.playMode != nullptr && !ctx.playMode->IsInEditor()) {
        return OpResult::Err("INVALID_PLAY_STATE", "Play 中はシーンを保存できません。先に play_control stop を実行してください");
    }

    const std::string requested = args.GetString("path");
    std::string relative;
    std::string absolute;
    if (!requested.empty()) {
        std::filesystem::path resolved;
        if (!ResolveProjectAssetFile(ctx, requested, resolved, relative)) {
            return OpResult::Err("BAD_PATH", "path は projectRoot 配下で指定してください: " + requested);
        }
        if (asset::ClassifyAssetExtension(util::FileSystem::PathToUtf8(resolved.extension())) != asset::AssetKind::Scene) {
            return OpResult::Err("BAD_PATH", ".scene を指定してください: " + relative);
        }
        absolute = resolved.generic_string();
    } else if (ctx.currentScenePath.empty()) {
        // 名前の決定は設計判断なので機械的に埋めない。AI に明示させる。
        return OpResult::Err("NO_SCENE_PATH", "現在のシーンは未保存です。path を指定してください");
    }

    if (args.GetBool("dryRun")) {
        OpResult preview;
        preview.data.Set("dryRun", true);
        preview.data.Set("would", std::string("scene.save"));
        preview.data.Set("path", relative.empty() ? ctx.currentScenePath : relative);
        return preview;
    }

    if (!ctx.saveScenePathImmediate(absolute)) {
        return OpResult::Err("SAVE_FAILED", "シーンの保存に失敗しました");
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
    op.desc     = "シーンを開く。path を省略するとファイルダイアログから開き (未保存の変更があれば確認する)、"
                  "path を渡すとダイアログなしで開く (未保存の変更は discardUnsaved=true を明示しない限り拒否する)。";
    op.caution  = "開き直すと Undo 履歴は破棄される。";
    op.kind     = OpKind::Action;
    op.dialog   = OpDialog::REQUIRED;
    op.params   = {
        PathParam("開く .scene のパス (projectRoot 相対)。省略するとダイアログから選ぶ"),
        DiscardUnsavedParam(),
        ImmediateParam(),
        DryRunParam(),
    };

    // 直接実行は失敗の理由を exec が返す (NOT_AVAILABLE で原因が隠れないよう poll を通す)。ダイアログ経路は従来どおり Prefab 編集中を禁じる。
    op.poll = [](const OpContext& c, const OpArgs& args) {
        return IsImmediate(args) || (c.ctx.activeScene != nullptr && !c.ctx.InPrefabEditMode());
    };
    op.exec = [openDialog = std::move(openDialog)](OpContext& c, const OpArgs& args) -> OpResult {
        if (IsImmediate(args)) {
            return OpenSceneImmediate(c, args);
        }
        if (!openDialog) {
            return OpResult::Err("NO_HOST", "ダイアログからシーンを開く機能が未接続です");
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
    op.desc     = "現在のシーンと未保存のアセットを保存する (Prefab 編集中は編集中の Prefab を保存する)。"
                  "path を渡すとダイアログとアセット一括保存なしで、そのパスへシーンを書く (別名保存。省略した直接実行は現在の保存先へ上書き)。";
    op.kind     = OpKind::Action;
    op.dialog   = OpDialog::POSSIBLE;
    op.params   = {
        PathParam("保存先 .scene のパス (projectRoot 相対)。省略すると現在の保存先"),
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
            return OpResult::Err("NO_HOST", "シーン保存機能が未接続です");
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
