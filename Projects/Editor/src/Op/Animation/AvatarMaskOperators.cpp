/// @file    AvatarMaskOperators.cpp
/// @brief   Avatar Mask (.mask) アセットを作成・編集する Operator。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note レイヤーに maskPath を割り当てられても、マスク自体を作れなければ MCP から上半身 / 下半身の出し分けを完結できない。アセット単位でファイルへ直接書く。
/// @note シーン状態ではないため UndoStack (シーン編集用) には載せない。他のアセット生成 (Controller / VFX) と同じ扱い。
/// @note 引数はすべて required = false で宣言し、必須かどうかは exec が固定の符号で返す。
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
        error = OpResult::Err("BAD_ARG", "bone is required.");
        return false;
    }

    auto it = std::find_if(mask.entries.begin(), mask.entries.end(),
        [&](const asset::AvatarMaskEntry& e) { return e.bonePath == bone; });

    if (action == "removeBone") {
        if (it == mask.entries.end()) {
            error = OpResult::Err("BONE_NOT_FOUND", "Entry not found: " + bone);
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
        return OpResult::Err("BAD_ARG", std::string("action is required: ") + AVATAR_MASK_ACTIONS);
    }

    const bool exists = util::file_io::Exists(absPath);
    if (action == "create") {
        if (exists && !ArgBool(args, "overwrite").value_or(false)) {
            return OpResult::Err("ALREADY_EXISTS", "Already exists (overwrite with overwrite=true): " + absPath);
        }
    } else if (!exists) {
        return OpResult::Err("NOT_FOUND", "Mask not found: " + absPath);
    }

    asset::AvatarMaskAsset mask;
    if (exists && action != "create") {
        if (!asset::LoadAvatarMaskAsset(absPath, mask)) {
            return OpResult::Err("LOAD_FAILED", "Cannot load the mask: " + absPath);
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
            return OpResult::Err("BAD_ARG", "defaultInclude (boolean) is required.");
        }
        mask.defaultInclude = *defaultInclude;
    } else if (action == "clear") {
        mask.entries.clear();
    } else if (action == "setBone" || action == "removeBone") {
        if (!EditBoneEntry(args, action, mask, error)) {
            return error;
        }
    } else {
        return OpResult::Err("BAD_ARG", std::string("Unknown action: ") + action + " (" + AVATAR_MASK_ACTIONS + ")");
    }

    // バスの dryRun。ここまでの検証は実行と同じで、ファイルへは書かない。応答はバスの契約 (DryRunPreview("avatarMask." + action)) と同じ。
    if (args.GetBool("dryRun")) {
        return DryRunResult("avatarMask." + action);
    }

    util::dir_util::EnsureDirectory(util::path_util::GetDirectory(absPath));
    if (!asset::SaveAvatarMaskAsset(absPath, mask)) {
        return OpResult::Err("SAVE_FAILED", "Cannot save the mask: " + absPath);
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
    op.desc     = "Creates, edits and saves an Avatar Mask (.mask). action is create / setBone / removeBone / clear / setDefaultInclude.";
    op.caution  = "Writes directly to the file. Undo does not restore the file. create overwrites an existing file with overwrite=true.";
    op.kind     = OpKind::Action;
    op.params   = {
        MakeParam("path", OpParamType::String, "Assets-relative or absolute .mask path (required)"),
        MakeParam("action", OpParamType::String, "create / setBone / removeBone / clear / setDefaultInclude (required)"),
        MakeParam("overwrite", OpParamType::Bool, "Whether create overwrites an existing file"),
        MakeParam("name", OpParamType::String, "Name of the mask to create"),
        MakeParam("defaultInclude", OpParamType::Bool, "Whether to include bones that have no entry"),
        MakeParam("skeletonSourcePath", OpParamType::String, "Skeleton import source of the mask to create"),
        MakeParam("bone", OpParamType::String, "Path of the target bone for setBone / removeBone"),
        MakeParam("weight", OpParamType::Float, "Weight for setBone. Clamped to 0 - 1"),
        MakeParam("includeChildren", OpParamType::Bool, "Whether setBone also includes descendant bones"),
        MakeParam("blendDepth", OpParamType::Int, "Blend depth for setBone. Values below 0 become 0"),
        DryRunParam(),
    };
    op.exec = ExecWriteMask;
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
