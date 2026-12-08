/// @file    SpriteMetaOperators.cpp
/// @brief   Texture の .meta の `[texture].sprites` を直接書き換える Operator (sprite.rename / sprite.slice)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note AI バスの sprite.rename / sprite.slice は、かつてハンドラーの中に編集の実体を持っていた。操作の定義を Operator に寄せ、バスは payload を引数へ写して呼ぶだけにする。
/// @note Sprite の編集は .meta の中で完結し Scene を要らない (Sprite Editor と同じ)。sprite.editor.* は開いている作業コピーを編集する別の操作で、こちらはファイルを直接書く。
/// @note ID はこの Sprite への参照そのもの。名前だけ変えて ID まで振り直すと `.scene` の参照がアトラス全面に化ける。slice も重なりで ID を引き継ぐ (Sprite Editor の Smart と同じ規則)。
/// @note 適用前の command を返す (deferredApply)。適用・dryRun・transaction は呼び出し側が行う。
/// @see Docs/design/sprite-reference.md
#include "SpriteMetaOperatorsInternal.hpp"

#include "ProjectFileResolve.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Authoring/SpriteSlicer.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <stb_image.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

namespace fbzz::editor {

OpResult LoadSpriteTextureSettings(const EditorContext& ctx, const std::string& requestedPath,
                                   std::filesystem::path& outFile, std::string& outRelative,
                                   asset::TextureImportSettings& outSettings)
{
    std::error_code ec;
    if (!ResolveProjectAssetFile(ctx, requestedPath, outFile, outRelative)
        || !std::filesystem::is_regular_file(outFile, ec)) {
        return OpResult::Err("ASSET_NOT_FOUND", "projectRoot 配下のテクスチャを指定してください");
    }
    if (!asset::GetCachedTextureImportSettings(outFile.generic_string(), outSettings)) {
        return OpResult::Err("NO_SPRITE_META",
            "この画像に .meta がありません。Inspector で Texture Type を Sprite にしてください");
    }
    if (outSettings.type != asset::TextureType::Sprite) {
        return OpResult::Err("NOT_A_SPRITE", "Texture Type が Sprite ではありません: " + outRelative);
    }
    return OpResult::Ok();
}

namespace {

/// @brief 履歴に出す名前。AI 経由の編集を editor.undoHistory で見分けられるよう、自動実行のときだけ接頭辞を付ける。
std::string HistoryLabel(const OpContext& context, const char* label)
{
    return context.source == OpInvocationSource::AUTOMATION ? std::string("AI: ") + label : std::string(label);
}

OpParam MakeParam(const char* name, OpParamType type, const char* desc)
{
    OpParam param;
    param.name     = name;
    param.type     = type;
    param.desc     = desc;
    param.required = false;
    return param;
}

/// @brief .meta を before / after へ書き換える command を作る。取り消しは書き換え前の設定へ戻す。
std::unique_ptr<ICommand> MakeSpriteMetaCommand(EditorContext& ctx, std::string label, const std::filesystem::path& absolute,
                                                const asset::TextureImportSettings& before,
                                                const asset::TextureImportSettings& after)
{
    const std::string metaPath = asset::MetaSidecarPath(absolute.generic_string());
    const auto write = [metaPath, absolute](const asset::TextureImportSettings& value) {
        asset::TextureAsset texture;
        texture.sourcePath = absolute.generic_string();
        texture.settings = value;
        const asset::TexDescSerializer serializer;
        (void)serializer.Save(texture, metaPath);
    };
    EditorContext* context = &ctx;
    return std::make_unique<LambdaCommand>(std::move(label),
        [write, after, context]() {
            write(after);
            context->requests.Post(request::RefreshAssetBrowser{});
        },
        [write, before, context]() {
            write(before);
            context->requests.Post(request::RefreshAssetBrowser{});
        });
}

OpResult DeferredResult(std::unique_ptr<ICommand> command, OpData detail)
{
    OpResult result;
    result.command = std::move(command);
    result.commandApplied = false;
    OpData data = OpData::MakeObject();
    data.Set("detail", std::move(detail));
    result.data = std::move(data);
    return result;
}

EditorOperator MakeSpriteMetaOperator(const char* id, const char* label, const char* desc, const char* undoLabel)
{
    EditorOperator op;
    op.id            = id;
    op.label         = label;
    op.category      = "Assets";
    op.desc          = desc;
    op.kind          = OpKind::Mutation;
    op.undoLabel     = undoLabel;
    op.deferredApply = true;
    op.params        = { MakeParam("path", OpParamType::String, "projectRoot 相対の Sprite テクスチャのパス") };
    return op;
}

void RegisterRenameOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeSpriteMetaOperator("sprite.rename", "Rename Sprite",
        "Sprite テクスチャの .meta で、Sprite 1 つの名前を変える。ID は変えない。", "Rename Sprite");
    op.params.push_back(MakeParam("sprite", OpParamType::String, "対象の Sprite の ID または名前"));
    op.params.push_back(MakeParam("name", OpParamType::String, "新しい名前 (テクスチャ内で一意)"));

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        std::filesystem::path absolute;
        std::string relative;
        asset::TextureImportSettings settings;
        if (OpResult loaded = LoadSpriteTextureSettings(context.ctx, args.GetString("path"), absolute, relative, settings);
            !loaded.ok) {
            return loaded;
        }
        const asset::TextureImportSettings before = settings;

        const std::string token = args.GetString("sprite");
        const std::string newName = args.GetString("name");
        if (token.empty() || newName.empty()) {
            return OpResult::Err("BAD_ARG", "sprite (ID または名前) と name が必要です");
        }
        const asset::SpriteRect* target = asset::FindSprite(settings, token);
        if (target == nullptr) {
            return OpResult::Err("SPRITE_NOT_FOUND", "この ID / 名前の Sprite がありません: " + token);
        }
        // 添字で指す。ID が空の (移行前の) `.meta` でも 1 件だけ確実に書き換えるため。
        const std::size_t targetIndex = static_cast<std::size_t>(target - settings.sprites.data());
        const std::string targetId = target->id;
        for (std::size_t i = 0; i < settings.sprites.size(); ++i) {
            if (i != targetIndex && settings.sprites[i].name == newName) {
                return OpResult::Err("DUPLICATE_NAME",
                    "同じ名前の Sprite が既にあります: " + newName
                    + " (名前は参照キーを兼ねるのでテクスチャ内で一意である必要があります)");
            }
        }
        settings.sprites[targetIndex].name = newName;

        OpData detail = OpData::MakeObject();
        detail.Set("path", OpData(relative));
        detail.Set("id", OpData(targetId));
        detail.Set("name", OpData(newName));
        detail.Set("reference", OpData(asset::MakeSpriteReference(relative, newName)));
        return DeferredResult(MakeSpriteMetaCommand(context.ctx, HistoryLabel(context, "Rename Sprite"), absolute, before, settings),
                              std::move(detail));
    };
    registry.Register(std::move(op));
}

void RegisterSliceOperator(OperatorRegistry& registry)
{
    EditorOperator op = MakeSpriteMetaOperator("sprite.slice", "Slice Sprite",
        "Sprite テクスチャを格子 (columns/rows か cellWidth/cellHeight) または自動 (sliceType=automatic) で切り分け、.meta の Sprite 矩形を更新する。"
        "mode は smart (既定。重なりで ID を引き継ぐ) / safe / replace (既存を消す)。",
        "Slice Sprite");
    op.params.push_back(MakeParam("sliceType", OpParamType::String, "automatic なら不透明部分で自動に切る。それ以外は格子"));
    op.params.push_back(MakeParam("mode", OpParamType::String, "既存の Sprite の扱い。smart / safe / replace"));
    op.params.push_back(MakeParam("prefix", OpParamType::String, "Sprite 名の接頭辞。省略するとテクスチャ名 + _"));
    op.params.push_back(MakeParam("columns", OpParamType::Int, "横の分割数"));
    op.params.push_back(MakeParam("rows", OpParamType::Int, "縦の分割数"));
    op.params.push_back(MakeParam("cellWidth", OpParamType::Int, "1 コマの幅 [px]"));
    op.params.push_back(MakeParam("cellHeight", OpParamType::Int, "1 コマの高さ [px]"));
    op.params.push_back(MakeParam("offsetX", OpParamType::Int, "格子の開始位置 X [px]"));
    op.params.push_back(MakeParam("offsetY", OpParamType::Int, "格子の開始位置 Y [px]"));
    op.params.push_back(MakeParam("paddingX", OpParamType::Int, "コマの間隔 X [px]"));
    op.params.push_back(MakeParam("paddingY", OpParamType::Int, "コマの間隔 Y [px]"));
    op.params.push_back(MakeParam("pivotX", OpParamType::Float, "ピボット X (0〜1)。省略すると 0.5"));
    op.params.push_back(MakeParam("pivotY", OpParamType::Float, "ピボット Y (0〜1)。省略すると 0.5"));
    op.params.push_back(MakeParam("keepEmptyRects", OpParamType::Bool, "透明なコマも残すか。省略すると true"));

    op.exec = [](OpContext& context, const OpArgs& args) -> OpResult {
        std::filesystem::path absolute;
        std::string relative;
        asset::TextureImportSettings settings;
        if (OpResult loaded = LoadSpriteTextureSettings(context.ctx, args.GetString("path"), absolute, relative, settings);
            !loaded.ok) {
            return loaded;
        }
        const asset::TextureImportSettings before = settings;

        // 生成も畳み込みも Sprite Editor と同じ実装を通す (`Editor/Asset/Authoring/SpriteSlicer.hpp`)。
        const std::string imagePath = util::FileSystem::PathToUtf8(absolute);
        const std::string modeName = args.GetString("mode");
        const spriteslice::ExistingMode mode =
            modeName == "replace" ? spriteslice::ExistingMode::DeleteExisting
          : modeName == "safe"    ? spriteslice::ExistingMode::Safe
                                  : spriteslice::ExistingMode::Smart;
        const std::string prefix = args.GetString("prefix").empty()
            ? util::FileSystem::PathToUtf8(absolute.stem()) + "_"
            : args.GetString("prefix");

        spriteslice::Result generated;
        if (args.GetString("sliceType") == "automatic") {
            spriteslice::AutoTrimParams params;
            params.pivotX   = args.GetFloat("pivotX", 0.5f);
            params.pivotY   = args.GetFloat("pivotY", 0.5f);
            params.baseName = prefix;
            generated = spriteslice::GenerateAutoTrim(imagePath, params);
        } else {
            int imageWidth = 0;
            int imageHeight = 0;
            if (!stbi_info(imagePath.c_str(), &imageWidth, &imageHeight, nullptr) || imageWidth <= 0 || imageHeight <= 0) {
                return OpResult::Err("DECODE_FAILED", "画像の寸法を取得できません: " + relative);
            }
            spriteslice::GridParams params;
            params.columns     = args.GetInt("columns", 0);
            params.rows        = args.GetInt("rows", 0);
            params.cellWidth   = args.GetInt("cellWidth", 0);
            params.cellHeight  = args.GetInt("cellHeight", 0);
            params.byCellCount = params.columns > 0 || params.rows > 0;
            if (!params.byCellCount && (params.cellWidth <= 0 || params.cellHeight <= 0)) {
                return OpResult::Err("BAD_ARG",
                    "columns/rows か cellWidth/cellHeight のどちらかを指定してください "
                    "(type=automatic なら不要です)");
            }
            if (params.byCellCount) {
                params.columns = std::max(1, params.columns);
                params.rows    = std::max(1, params.rows);
            }
            params.offsetX        = args.GetInt("offsetX", 0);
            params.offsetY        = args.GetInt("offsetY", 0);
            params.paddingX       = args.GetInt("paddingX", 0);
            params.paddingY       = args.GetInt("paddingY", 0);
            params.pivotX         = args.GetFloat("pivotX", 0.5f);
            params.pivotY         = args.GetFloat("pivotY", 0.5f);
            params.keepEmptyRects = args.GetBool("keepEmptyRects", true);
            params.baseName       = prefix;
            generated = spriteslice::GenerateGrid(imagePath, static_cast<std::uint32_t>(imageWidth),
                                                  static_cast<std::uint32_t>(imageHeight), params);
        }
        if (!generated.error.empty()) {
            return OpResult::Err("EMPTY_SLICE", generated.error);
        }

        int reused = 0;
        settings.sprites = spriteslice::MergeIntoExisting(before.sprites, std::move(generated.sprites), mode, &reused);
        settings.spriteMode = asset::SpriteMode::Multiple;

        OpData detail = OpData::MakeObject();
        detail.Set("path", OpData(relative));
        detail.Set("count", OpData(static_cast<int>(settings.sprites.size())));
        detail.Set("reusedIds", OpData(reused));
        // replace 以外は既存の矩形を消さないため、参照が切れるのは replace のときだけ。
        detail.Set("brokenReferences",
            OpData(mode == spriteslice::ExistingMode::DeleteExisting ? static_cast<int>(before.sprites.size()) : 0));
        return DeferredResult(MakeSpriteMetaCommand(context.ctx, HistoryLabel(context, "Slice Sprite"), absolute, before, settings),
                              std::move(detail));
    };
    registry.Register(std::move(op));
}

} // namespace

void RegisterSpriteMetaOperators(OperatorRegistry& registry)
{
    RegisterRenameOperator(registry);
    RegisterSliceOperator(registry);
}

} // namespace fbzz::editor
