/// @file    MotionVectorOperators.cpp
/// @brief   Flipbook アトラスのモーションベクターを生成し、任意で .mat へ接続する Operator (vfx.generate_motion_vectors)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの vfx.generateMotionVectors の編集の実体は、この Operator が持つ。バスは payload を引数へ写して呼ぶだけ。
/// @note モーションベクター生成はテクスチャファイルだけを扱い Scene を必要としない (独立 VFX Editor にはゲーム Scene が無い)。
/// @note 適用前の command を返す (deferredApply)。生成は dryRun でもファイルを書かないよう、command の実行時に行う。
#include "MotionVectorOperatorsInternal.hpp"

#include "Op/Asset/ProjectFileResolve.hpp"
#include "Op/OperatorSupport.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectors.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Registry/AssetKind.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <utility>

namespace fbzz::editor {

namespace {

} // namespace

void RegisterMotionVectorOperators(OperatorRegistry& registry)
{
    EditorOperator op;
    op.id            = "vfx.generate_motion_vectors";
    op.label         = "Generate Motion Vectors";
    op.category      = "Effects";
    op.desc          = "Generates a motion-vector PNG (`<texture>_mv.png`) from a Flipbook atlas. If materialPath is given, writes the result and the recommended strength to the .mat.";
    op.caution       = "The generated PNG is not deleted by Undo (to avoid destroying a hand-made atlas of the same name). Only the .mat rewrite is undone.";
    op.kind          = OpKind::Mutation;
    op.undoLabel     = "Generate Motion Vectors";
    op.deferredApply = true;
    op.params = {
        MakeParam("texturePath", OpParamType::String, "projectRoot-relative path of the Flipbook atlas"),
        MakeParam("columns", OpParamType::Int, "Number of frames across the atlas. Defaults to 1"),
        MakeParam("rows", OpParamType::Int, "Number of frames down the atlas. Defaults to 1"),
        MakeParam("searchRadius", OpParamType::Int, "Maximum distance [px] to search for a match in the next frame"),
        MakeParam("loop", OpParamType::Bool, "Whether to also analyze the motion from the last frame to the first"),
        MakeParam("rowSequences", OpParamType::Bool, "Whether to treat each row as an independent animation"),
        MakeParam("materialPath", OpParamType::String, "projectRoot-relative .mat. If given, the generated MV and the recommended strength are written"),
    };

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        namespace fs = std::filesystem;
        EditorContext& ctx = context.ctx;
        fs::path textureFile;
        std::string texturePath;
        if (!ResolveProjectFile(ctx, args.GetString("texturePath"), textureFile, texturePath)
            || !fs::is_regular_file(textureFile)) {
            return OpResult::Err("TEXTURE_NOT_FOUND", "Specify a texture under projectRoot.");
        }
        asset::FlipbookMotionVectorSettings settings;
        settings.columns = args.GetInt("columns", 1);
        settings.rows = args.GetInt("rows", 1);
        if (args.Has("searchRadius")) {
            settings.searchRadius = args.GetInt("searchRadius");
        }
        if (args.Has("loop")) {
            settings.loop = args.GetBool("loop");
        }
        if (args.Has("rowSequences")) {
            settings.rowSequences = args.GetBool("rowSequences");
        }

        // 任意で生成した MV と推奨 strength を `.mat` へ書き込む。strength は生成結果 (最大移動量) でしか決まらないため。
        // 生成は dryRun でもファイルを書かないよう Lambda 内で行うため、適用も同じ場所で行う。
        fs::path materialFile;
        std::string materialPath;
        asset::MaterialAssetAuthoring oldMaterial;
        const bool applyToMaterial = !args.GetString("materialPath").empty();
        if (applyToMaterial) {
            if (!ResolveProjectFile(ctx, args.GetString("materialPath"), materialFile, materialPath)
                || asset::ClassifyAssetExtension(util::path_util::ToUtf8(materialFile.extension())) != asset::AssetKind::Material
                || !fs::is_regular_file(materialFile)) {
                return OpResult::Err("MATERIAL_NOT_FOUND", "Specify a .mat under projectRoot.");
            }
            if (!asset::LoadMaterialAssetFromFile(materialFile.generic_string(), oldMaterial)) {
                return OpResult::Err("MATERIAL_READ_FAILED", "Cannot read the MaterialAsset: " + materialPath);
            }
        }
        fs::path motionRelative(texturePath);
        motionRelative.replace_extension();
        motionRelative += "_mv.png";

        // MV の生成は新規ファイルを足すだけなので Undo で消さない。同名の MV が既にあった場合、
        // ユーザーが手で用意したアトラスを破壊しうるため、生成物の削除は AssetBrowser から明示的に行わせる。
        // `.mat` を書き換えた場合だけ、その書き換えを Undo で元に戻す。
        EditorContext* contextPtr = &ctx;
        const std::string resolved = textureFile.generic_string();
        const std::string motionPath = motionRelative.generic_string();
        OpResult result;
        result.command = std::make_unique<LambdaCommand>(
            HistoryLabel(context, "Generate Motion Vectors"),
            [contextPtr, resolved, settings, applyToMaterial, materialFile, oldMaterial, motionPath]() {
                const auto generated = asset::GenerateFlipbookMotionVectors(resolved, settings);
                if (!generated.success) {
                    return;
                }
                contextPtr->requests.Post(request::RefreshAssetBrowser{});
                if (!applyToMaterial) {
                    return;
                }
                asset::MaterialAssetAuthoring updated = oldMaterial;
                updated.textures["tex5"] = motionPath;
                updated.particle.flipbook.motionVectorFlipbook = true;
                updated.particle.flipbook.motionVectorStrength = generated.recommendedStrength;
                updated.particle.flipbook.flipbookFrameBlending = true;
                if (asset::SaveMaterialAssetToFile(materialFile.generic_string(), updated)) {
                    asset::AssetManager::ReloadPath(materialFile.generic_string());
                }
            },
            [contextPtr, applyToMaterial, materialFile, oldMaterial]() {
                if (!applyToMaterial) {
                    return;
                }
                if (asset::SaveMaterialAssetToFile(materialFile.generic_string(), oldMaterial)) {
                    asset::AssetManager::ReloadPath(materialFile.generic_string());
                }
                contextPtr->requests.Post(request::RefreshAssetBrowser{});
            });
        result.commandApplied = false;
        return result;
    };
    registry.Register(std::move(op));
}

} // namespace fbzz::editor
