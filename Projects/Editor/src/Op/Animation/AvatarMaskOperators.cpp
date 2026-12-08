/// @file    AvatarMaskOperators.cpp
/// @brief   Avatar Mask (.mask) アセットを作成・編集する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note レイヤーに maskPath を割り当てられても、マスク自体を作れなければ MCP から上半身 / 下半身の出し分けを完結できない。アセット単位でファイルへ直接書く。
/// @note シーン状態ではないため UndoStack (シーン編集用) には載せない。他のアセット生成 (Controller / VFX) と同じ扱い。
/// @note 引数はすべて required = false で宣言し、必須かどうかは exec が従来の符号で返す。
/// @see Docs/design/editor-operator-model.md
#include <Editor/Op/OperatorGroups.hpp>

#include "Op/Animation/AnimationOperatorsInternal.hpp"
#include "Op/Animation/AnimatorOperatorSupport.hpp"

#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Editor/EditorContext.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>

#include <algorithm>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

using namespace animator_op;

constexpr const char* AVATAR_MASK_ACTIONS = "create/setBone/removeBone/clear/setDefaultInclude";

/// @brief setBone / removeBone の本体。bone で entry を引き、upsert か削除を行う。
/// @param[out] error 失敗時のエラー。符号は BAD_ARG / BONE_NOT_FOUND。
bool EditBoneEntry(const OpArgs& args, const std::string& action, asset::AvatarMaskAsset& mask, OpResult& error)
{
    const std::string bone = args.GetString("bone");
    if (bone.empty()) {
        error = OpResult::Err("BAD_ARG", "bone が必要です");
        return false;
    }

    auto it = std::find_if(mask.entries.begin(), mask.entries.end(),
        [&](const asset::AvatarMaskEntry& e) { return e.bonePath == bone; });

    if (action == "removeBone") {
        if (it == mask.entries.end()) {
            error = OpResult::Err("BONE_NOT_FOUND", "エントリが見つかりません: " + bone);
            return false;
        }
        mask.entries.erase(it);
        return true;
    }

    // setBone は upsert。既存があれば指定キーだけ更新する。
    asset::AvatarMaskEntry prototype;
    if (it != mask.entries.end()) {
        prototype = *it;
    }
    prototype.bonePath = bone;
    if (const auto weight = ArgFloat(args, "weight")) {
        prototype.weight = std::clamp(*weight, 0.0f, 1.0f);
    }
    if (const auto includeChildren = ArgBool(args, "includeChildren")) {
        prototype.includeChildren = *includeChildren;
    }
    if (const auto blendDepth = ArgInt(args, "blendDepth")) {
        prototype.blendDepth = (std::max)(0, *blendDepth);
    }
    if (it != mask.entries.end()) {
        *it = prototype;
    } else {
        mask.entries.push_back(std::move(prototype));
    }
    return true;
}

OpResult ExecWriteMask(OpContext& context, const OpArgs& args)
{
    EditorContext& ctx = context.ctx;
    const std::string path = args.GetString("path");
    std::string absPath;
    OpResult error;
    if (!ResolveAvatarMaskPath(ctx, path, absPath, error)) {
        return error;
    }

    const std::string action = args.GetString("action");
    if (action.empty()) {
        return OpResult::Err("BAD_ARG", std::string("action が必要です: ") + AVATAR_MASK_ACTIONS);
    }

    const bool exists = util::file_io::Exists(absPath);
    if (action == "create") {
        if (exists && !ArgBool(args, "overwrite").value_or(false)) {
            return OpResult::Err("ALREADY_EXISTS", "既に存在します (overwrite=true で上書き): " + absPath);
        }
    } else if (!exists) {
        return OpResult::Err("NOT_FOUND", "マスクが見つかりません: " + absPath);
    }

    asset::AvatarMaskAsset mask;
    if (exists && action != "create") {
        if (!asset::LoadAvatarMaskAsset(absPath, mask)) {
            return OpResult::Err("LOAD_FAILED", "マスクを読み込めません: " + absPath);
        }
    }

    if (action == "create") {
        mask = asset::AvatarMaskAsset{};
        mask.name = util::path_util::GetFilename(absPath);
        if (const auto name = ArgString(args, "name")) {
            mask.name = *name;
        }
        if (const auto defaultInclude = ArgBool(args, "defaultInclude")) {
            mask.defaultInclude = *defaultInclude;
        }
        if (const auto skeleton = ArgString(args, "skeletonSourcePath")) {
            mask.skeletonSourcePath = *skeleton;
        }
    } else if (action == "setDefaultInclude") {
        const auto defaultInclude = ArgBool(args, "defaultInclude");
        if (!defaultInclude) {
            return OpResult::Err("BAD_ARG", "defaultInclude (真偽) が必要です");
        }
        mask.defaultInclude = *defaultInclude;
    } else if (action == "clear") {
        mask.entries.clear();
    } else if (action == "setBone" || action == "removeBone") {
        if (!EditBoneEntry(args, action, mask, error)) {
            return error;
        }
    } else {
        return OpResult::Err("BAD_ARG", std::string("未知の action: ") + action + " (" + AVATAR_MASK_ACTIONS + ")");
    }

    // バスの dryRun。ここまでの検証は実行と同じで、ファイルへは書かない。応答はバスの契約 (DryRunPreview("avatarMask." + action)) と同じ。
    if (args.GetBool("dryRun")) {
        return DryRunResult("avatarMask." + action);
    }

    util::dir_util::EnsureDirectory(util::path_util::GetDirectory(absPath));
    if (!asset::SaveAvatarMaskAsset(absPath, mask)) {
        return OpResult::Err("SAVE_FAILED", "マスクを保存できません: " + absPath);
    }
    ctx.requests.Post(request::RefreshAssetBrowser{});
    return OpResult::Data(AvatarMaskData(mask, path));
}

} // namespace

void RegisterAvatarMaskWriteOperator(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id       = "avatar_mask.write";
    op.label    = "Write Avatar Mask";
    op.category = "Animation";
    op.desc     = "Avatar Mask (.mask) を作成・編集して保存する。action は create / setBone / removeBone / clear / setDefaultInclude。";
    op.caution  = "ファイルへ直接書く。Undo ではファイルは戻らない。create は overwrite=true で既存を上書きする。";
    op.kind     = OpKind::Action;
    op.params   = {
        MakeParam("path", OpParamType::String, "Assets 相対か絶対の .mask パス (必須)"),
        MakeParam("action", OpParamType::String, "create / setBone / removeBone / clear / setDefaultInclude (必須)"),
        MakeParam("overwrite", OpParamType::Bool, "create で既存ファイルを上書きするか"),
        MakeParam("name", OpParamType::String, "create するマスクの名前"),
        MakeParam("defaultInclude", OpParamType::Bool, "エントリに無いボーンを含めるか"),
        MakeParam("skeletonSourcePath", OpParamType::String, "create するマスクの Skeleton 取り込み元"),
        MakeParam("bone", OpParamType::String, "setBone / removeBone の対象ボーンのパス"),
        MakeParam("weight", OpParamType::Float, "setBone の重み。0 〜 1 に収める"),
        MakeParam("includeChildren", OpParamType::Bool, "setBone で子孫ボーンも含めるか"),
        MakeParam("blendDepth", OpParamType::Int, "setBone のブレンド深さ。0 未満は 0"),
        DryRunParam(),
    };
    op.exec = ExecWriteMask;
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
