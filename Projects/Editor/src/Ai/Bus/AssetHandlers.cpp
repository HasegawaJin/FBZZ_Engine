/// @file    AssetHandlers.cpp
/// @brief   asset.* / sprite.* / vfx.generateMotionVectors のハンドラー。
/// @author  Hasegawa Jin
/// @date    2026-09-17
#include "BusInternal.hpp"
#include "OperatorBacked.hpp"
#include "PayloadArgs.hpp"
#include "Op/Asset/AssetImportOperatorsInternal.hpp"
#include "Op/Asset/SpriteMetaOperatorsInternal.hpp"
#include "Op/Effects/MotionVectorOperatorsInternal.hpp"

#include <Editor/Diagnostics/Logging/BuildConsole.hpp>
#include <Editor/Asset/Authoring/SpriteSlicer.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Core/Util/FileSystem.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectors.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <stb_image.h>
#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor::ai::bus {

using scene::GameObject;
using scene::EntityID;

namespace {

/// @brief projectRoot 相対の dir を非再帰列挙する (projectRoot 外は拒否)。
OpResult DoAssetList(editor::EditorContext& ctx, const JsonValue& payload)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty()) {
        return OpResult::Err("NO_PROJECT", "projectRoot が未設定です");
    }

    std::error_code ec;
    fs::path base = fs::path(ctx.projectRoot);
    const std::string dir = StringField(payload, "dir");
    if (!dir.empty()) {
        base /= fs::path(dir);
    }

    const fs::path canonicalBase = fs::weakly_canonical(base, ec);
    const fs::path canonicalRoot = fs::weakly_canonical(fs::path(ctx.projectRoot), ec);
    if (ec) {
        return OpResult::Err("BAD_PATH", "パス解決に失敗しました");
    }

    // projectRoot の外 (`..` を含む) は列挙させない。
    const std::string baseStr = canonicalBase.generic_string();
    const std::string rootStr = canonicalRoot.generic_string();
    if (baseStr.rfind(rootStr, 0) != 0) {
        return OpResult::Err("BAD_PATH", "projectRoot の外は列挙できません");
    }
    if (!fs::is_directory(canonicalBase, ec)) {
        return OpResult::Err("NOT_A_DIR", "ディレクトリではありません: " + dir);
    }

    JsonValue entries = JsonValue::MakeArray();
    for (const auto& item : fs::directory_iterator(canonicalBase, fs::directory_options::skip_permission_denied, ec)) {
        JsonValue entry = JsonValue::MakeObject();
        entry.Set("name", JsonValue(item.path().filename().generic_string()));
        entry.Set("dir", JsonValue(item.is_directory(ec)));
        entries.Push(std::move(entry));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("dir", JsonValue(dir));
    result.Set("entries", std::move(entries));
    return OkJson(std::move(result));
}

bool IsTextAssetExtension(const std::string& extension)
{
    static const std::unordered_set<std::string> extensions = {
        ".scene", ".prefab", ".mat", ".tex", ".terrain", ".animcontroller", ".vfx", ".fluid",
        ".toml", ".json", ".meta", ".hpp", ".cpp", ".cs", ".csproj", ".hlsl", ".hlsli"
    };
    return extensions.contains(util::StringUtils::ToLowerCopy(extension));
}

bool ReadSmallTextFile(const std::filesystem::path& path, std::string& outText)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size > 2u * 1024u * 1024u || !IsTextAssetExtension(path.extension().string())) {
        return false;
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return false;
    }
    outText.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    return true;
}

std::vector<std::string> ExtractAssetReferences(const std::string& text)
{
    std::vector<std::string> references;
    const std::string lower = util::StringUtils::ToLowerCopy(text);
    size_t position = 0;
    while ((position = lower.find("assets/", position)) != std::string::npos) {
        size_t end = position;
        while (end < text.size()) {
            const char character = text[end];
            if (character == '"' || character == '\'' || character == '\r' || character == '\n'
                || character == ']' || character == '}' || character == ',') {
                break;
            }
            ++end;
        }
        std::string reference = text.substr(position, end - position);
        std::replace(reference.begin(), reference.end(), '\\', '/');
        while (!reference.empty() && std::isspace(static_cast<unsigned char>(reference.back()))) {
            reference.pop_back();
        }
        if (!reference.empty()
            && std::find(references.begin(), references.end(), reference) == references.end()) {
            references.push_back(std::move(reference));
        }
        position = end > position ? end : position + 1;
    }
    return references;
}

OpResult DoAssetInspect(editor::EditorContext& ctx, const JsonValue& payload)
{
    namespace fs = std::filesystem;
    fs::path path;
    std::string relative;
    if (!ResolveProjectFile(ctx, StringField(payload, "path"), path, relative)) {
        return OpResult::Err("BAD_PATH", "projectRoot 配下のアセットを指定してください");
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return OpResult::Err("ASSET_NOT_FOUND", "アセットが見つかりません: " + relative);
    }

    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("extension", JsonValue(util::StringUtils::ToLowerCopy(path.extension().string())));
    result.Set("sizeBytes", JsonValue(static_cast<std::int64_t>(fs::file_size(path, ec))));
    result.Set("modifiedTicks", JsonValue(static_cast<std::int64_t>(fs::last_write_time(path, ec).time_since_epoch().count())));
    const std::string extension = util::StringUtils::ToLowerCopy(path.extension().string());
    result.Set("directThumbnail", JsonValue(extension == ".png" || extension == ".jpg" || extension == ".jpeg"));

    std::string text;
    JsonValue references = JsonValue::MakeArray();
    if (ReadSmallTextFile(path, text)) {
        for (const std::string& reference : ExtractAssetReferences(text)) {
            references.Push(JsonValue(reference));
        }
    }
    result.Set("references", std::move(references));

    JsonValue referencedBy = JsonValue::MakeArray();
    int totalReferrers = 0;
    const std::string needle = util::StringUtils::ToLowerCopy(relative);
    const fs::path assetsRoot = asset::ProjectAssetsDirPath(fs::path(ctx.projectRoot));
    for (fs::recursive_directory_iterator iterator(assetsRoot, fs::directory_options::skip_permission_denied, ec), end;
         iterator != end; iterator.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!iterator->is_regular_file(ec) || iterator->path() == path) {
            continue;
        }
        std::string candidateText;
        if (!ReadSmallTextFile(iterator->path(), candidateText)
            || util::StringUtils::ToLowerCopy(candidateText).find(needle) == std::string::npos) {
            continue;
        }
        ++totalReferrers;
        if (referencedBy.AsArray().size() < 100) {
            referencedBy.Push(JsonValue(fs::relative(iterator->path(), fs::path(ctx.projectRoot), ec).generic_string()));
        }
    }
    result.Set("referencedBy", std::move(referencedBy));
    result.Set("referrerCount", JsonValue(totalReferrers));
    return OkJson(std::move(result));
}

OpResult DoAssetFindUnused(editor::EditorContext& ctx, const JsonValue& payload)
{
    namespace fs = std::filesystem;
    if (ctx.projectRoot.empty()) {
        return OpResult::Err("NO_PROJECT", "projectRoot が未設定です");
    }
    const JsonValue* limitValue = payload.Find("limit");
    const int limit = std::clamp(limitValue != nullptr && limitValue->IsNumber() ? limitValue->AsInt() : 100, 1, 500);
    const fs::path projectRoot(ctx.projectRoot);
    const fs::path assetsRoot = asset::ProjectAssetsDirPath(projectRoot);
    std::error_code ec;
    std::unordered_set<std::string> referenced;
    std::vector<fs::path> candidates;
    static const std::unordered_set<std::string> candidateExtensions = {
        ".mat", ".mesh", ".tex", ".prefab", ".animcontroller", ".vfx", ".wav", ".ogg", ".fbx", ".obj", ".gltf", ".glb", ".png", ".jpg", ".dds"
    };
    for (fs::recursive_directory_iterator iterator(assetsRoot, fs::directory_options::skip_permission_denied, ec), end;
         iterator != end; iterator.increment(ec)) {
        if (ec) {
            ec.clear();
            continue;
        }
        if (!iterator->is_regular_file(ec)) {
            continue;
        }
        const std::string extension = util::StringUtils::ToLowerCopy(iterator->path().extension().string());
        if (candidateExtensions.contains(extension)) {
            candidates.push_back(iterator->path());
        }
        std::string text;
        if (!ReadSmallTextFile(iterator->path(), text)) {
            continue;
        }
        for (const std::string& reference : ExtractAssetReferences(text)) {
            referenced.insert(util::StringUtils::ToLowerCopy(reference));
        }
    }

    JsonValue unused = JsonValue::MakeArray();
    int total = 0;
    for (const fs::path& candidate : candidates) {
        const std::string relative = fs::relative(candidate, projectRoot, ec).generic_string();
        if (referenced.contains(util::StringUtils::ToLowerCopy(relative))) {
            continue;
        }
        ++total;
        if (static_cast<int>(unused.AsArray().size()) < limit) {
            unused.Push(JsonValue(relative));
        }
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("assets", std::move(unused));
    result.Set("count", JsonValue(total));
    result.Set("truncated", JsonValue(total > limit));
    result.Set("heuristic", JsonValue(true));
    return OkJson(std::move(result));
}

OpResult DoAssetThumbnail(editor::EditorContext& ctx, const JsonValue& payload)
{
    namespace fs = std::filesystem;
    fs::path path;
    std::string relative;
    if (!ResolveProjectFile(ctx, StringField(payload, "path"), path, relative)) {
        return OpResult::Err("BAD_PATH", "projectRoot 配下の画像を指定してください");
    }
    const std::string extension = util::StringUtils::ToLowerCopy(path.extension().string());
    const char* mime = extension == ".png" ? "image/png"
        : (extension == ".jpg" || extension == ".jpeg" ? "image/jpeg" : nullptr);
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (mime == nullptr || ec || size == 0 || size > 16u * 1024u * 1024u) {
        return OpResult::Err("NO_DIRECT_THUMBNAIL", "PNG/JPEG の直接サムネイルだけを取得できます");
    }
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return OpResult::Err("ASSET_READ_FAILED", "画像を読み取れません: " + relative);
    }
    std::vector<uint8_t> bytes(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>{});
    JsonValue result = JsonValue::MakeObject();
    result.Set("mimeType", JsonValue(mime));
    result.Set("base64", JsonValue(Base64Encode(bytes)));
    result.Set("path", JsonValue(relative));
    return OkJson(std::move(result));
}
}

/// @name Sprite (Texture のサブアセット)
/// @note Sprite は独立ファイルではないため `asset.list` / `asset.thumbnail` から見えない。
///       一覧・切り抜き (`sprite.list` / `sprite.thumbnail`) が無いと AI は UUID を書き写す以外に割り当てられない。
/// @see Docs/design/sprite-reference.md

/// @brief sprites を持たない Single Texture の暗黙参照 (`ResolveSpriteReference` の Single) かを判定する。
/// @note この 1 枚は ID を持たないため、ID が引けないことを壊れていると判定してはいけない。
bool IsImplicitSingleSprite(const std::string& texturePath, const std::string& token)
{
    asset::TextureImportSettings settings;
    if (!asset::GetCachedTextureImportSettings(texturePath, settings)) {
        return false;
    }
    if (settings.type != asset::TextureType::Sprite
        || settings.spriteMode != asset::SpriteMode::Single
        || !settings.sprites.empty()) {
        return false;
    }
    return token == util::FileSystem::PathToUtf8(
        util::FileSystem::PathFromUtf8(texturePath).stem());
}
namespace {

/// @brief 参照文字列は「そのまま貼れる完成形」を返す。
/// @note AI に組み立てさせると `::sprite::` 区切りの写し間違いが静かにアトラス全面へ化ける。
std::string MakeSpriteReferenceFor(const std::string& relativeTexturePath,
                                   const asset::SpriteRect& sprite,
                                   bool nameIsUnique)
{
    const bool useName = nameIsUnique && !sprite.name.empty();
    return asset::MakeSpriteReference(relativeTexturePath,
                                      useName ? sprite.name : sprite.id);
}

bool LoadSpriteSettings(editor::EditorContext& ctx, const JsonValue& payload,
                        std::filesystem::path& outFile, std::string& outRelative,
                        asset::TextureImportSettings& outSettings, OpResult& err)
{
    OpResult loaded = LoadSpriteTextureSettings(ctx, StringField(payload, "path"), outFile, outRelative, outSettings);
    if (!loaded.ok) {
        err = std::move(loaded);
        return false;
    }
    return true;
}

/// @brief 名前がテクスチャ内で一意かを引けるようにする。
/// @note 重複した名前はどちらを指すか決まらないため、その Sprite だけ ID で返す。
std::unordered_map<std::string, int> CountSpriteNames(
    const asset::TextureImportSettings& settings)
{
    std::unordered_map<std::string, int> counts;
    for (const asset::SpriteRect& sprite : settings.sprites) {
        ++counts[sprite.name];
    }
    return counts;
}

OpResult DoSpriteList(editor::EditorContext& ctx, const JsonValue& payload)
{
    std::filesystem::path file;
    std::string relative;
    asset::TextureImportSettings settings;
    OpResult err = OkJson(JsonValue::MakeObject());
    if (!LoadSpriteSettings(ctx, payload, file, relative, settings, err)) {
        return err;
    }

    const auto nameCounts = CountSpriteNames(settings);
    JsonValue sprites = JsonValue::MakeArray();
    for (const asset::SpriteRect& sprite : settings.sprites) {
        const auto found = nameCounts.find(sprite.name);
        const bool unique = found != nameCounts.end() && found->second == 1;
        JsonValue item = JsonValue::MakeObject();
        item.Set("id", JsonValue(sprite.id));
        item.Set("name", JsonValue(sprite.name));
        item.Set("x", JsonValue(static_cast<int>(sprite.x)));
        item.Set("y", JsonValue(static_cast<int>(sprite.y)));
        item.Set("width", JsonValue(static_cast<int>(sprite.width)));
        item.Set("height", JsonValue(static_cast<int>(sprite.height)));
        item.Set("pivotX", JsonValue(static_cast<double>(sprite.pivotX)));
        item.Set("pivotY", JsonValue(static_cast<double>(sprite.pivotY)));
        item.Set("reference", JsonValue(MakeSpriteReferenceFor(relative, sprite, unique)));
        if (!unique) {
            item.Set("nameIsAmbiguous", JsonValue(true));
        }
        sprites.Push(std::move(item));
    }
    JsonValue result = JsonValue::MakeObject();
    result.Set("path", JsonValue(relative));
    result.Set("spriteMode", JsonValue(settings.spriteMode == asset::SpriteMode::Multiple
                                       ? "Multiple" : "Single"));
    result.Set("pixelsPerUnit", JsonValue(static_cast<double>(settings.pixelsPerUnit)));
    result.Set("count", JsonValue(static_cast<int>(settings.sprites.size())));
    result.Set("sprites", std::move(sprites));
    result.Set("hint", JsonValue(std::string(
        "reference をそのまま UIImage.texturePath / SpriteRenderer.spritePath / "
        ".mat の albedo (メッシュ描画の .mat のみ — Particle / UI / Decal は切り抜きが効きません) / "
        ".fluid の texture 発生源へ入れてください (component_set)。"
        "どのコマがどの絵かは sprite_thumbnail で確認できます。"
        "名前は sprite_rename で付け直せます (ID は変わらないので既存の参照は切れません)。")));
    return OkJson(std::move(result));
}

/// @brief `sprite.thumbnail`: 1 コマだけを切り抜いた PNG を返す。
/// @note シート全体を返しても何番目かは見えず、絵を見て選べる形が名前付け・割り当てを AI へ任せる最低条件になる。
OpResult DoSpriteThumbnail(editor::EditorContext& ctx, const JsonValue& payload)
{
    std::filesystem::path file;
    std::string relative;
    asset::TextureImportSettings settings;
    OpResult err = OkJson(JsonValue::MakeObject());
    if (!LoadSpriteSettings(ctx, payload, file, relative, settings, err)) {
        return err;
    }

    const std::string token = StringField(payload, "sprite");
    if (token.empty()) {
        return OpResult::Err("BAD_ARG", "sprite (ID または名前) が必要です");
    }
    const asset::SpriteRect* sprite = asset::FindSprite(settings, token);
    if (sprite == nullptr)
        return OpResult::Err("SPRITE_NOT_FOUND",
            "この ID / 名前の Sprite がありません: " + token + " (sprite_list で確認してください)");

    int sourceWidth = 0;
    int sourceHeight = 0;
    int channels = 0;
    stbi_uc* pixels = stbi_load(util::FileSystem::PathToUtf8(file).c_str(),
                                &sourceWidth, &sourceHeight, &channels, 4);
    if (pixels == nullptr || sourceWidth <= 0 || sourceHeight <= 0) {
        if (pixels) {
            stbi_image_free(pixels);
        }
        return OpResult::Err("DECODE_FAILED", "画像をデコードできません: " + relative);
    }

    // 幅 / 高さ 0 は「画像全体」を意味する (Single Sprite の表現)。
    const int rectX = std::clamp(static_cast<int>(sprite->x), 0, sourceWidth - 1);
    const int rectY = std::clamp(static_cast<int>(sprite->y), 0, sourceHeight - 1);
    const int rectW = sprite->width > 0
        ? std::min(static_cast<int>(sprite->width), sourceWidth - rectX) : sourceWidth - rectX;
    const int rectH = sprite->height > 0
        ? std::min(static_cast<int>(sprite->height), sourceHeight - rectY) : sourceHeight - rectY;
    if (rectW <= 0 || rectH <= 0) {
        stbi_image_free(pixels);
        return OpResult::Err("EMPTY_RECT", "Sprite の矩形が空です");
    }

    // 転送量を抑えるため長辺 256 までへ間引く。コマの識別に等倍は要らない。
    constexpr int kMaxSide = 256;
    const int step = std::max(1, (std::max(rectW, rectH) + kMaxSide - 1) / kMaxSide);
    const int outWidth = std::max(1, rectW / step);
    const int outHeight = std::max(1, rectH / step);
    std::vector<uint8_t> cropped(static_cast<size_t>(outWidth) * outHeight * 4);
    for (int y = 0; y < outHeight; ++y) {
        for (int x = 0; x < outWidth; ++x) {
            const size_t src = (static_cast<size_t>(rectY + y * step) * sourceWidth
                                + static_cast<size_t>(rectX + x * step)) * 4;
            const size_t dst = (static_cast<size_t>(y) * outWidth + x) * 4;
            std::memcpy(cropped.data() + dst, pixels + src, 4);
        }
    }
    stbi_image_free(pixels);

    size_t pngSize = 0;
    void* png = tdefl_write_image_to_png_file_in_memory_ex(
        cropped.data(), outWidth, outHeight, 4, &pngSize, 6, MZ_FALSE);
    if (png == nullptr || pngSize == 0) {
        if (png) {
            mz_free(png);
        }
        return OpResult::Err("ENCODE_FAILED", "PNG へ変換できません");
    }
    const std::vector<uint8_t> bytes(static_cast<uint8_t*>(png),
                                     static_cast<uint8_t*>(png) + pngSize);
    mz_free(png);

    const auto nameCounts = CountSpriteNames(settings);
    const auto found = nameCounts.find(sprite->name);
    JsonValue result = JsonValue::MakeObject();
    result.Set("mimeType", JsonValue("image/png"));
    result.Set("base64", JsonValue(Base64Encode(bytes)));
    result.Set("width", JsonValue(outWidth));
    result.Set("height", JsonValue(outHeight));
    result.Set("sourceWidth", JsonValue(rectW));
    result.Set("sourceHeight", JsonValue(rectH));
    result.Set("name", JsonValue(sprite->name));
    result.Set("reference", JsonValue(MakeSpriteReferenceFor(
        relative, *sprite, found != nameCounts.end() && found->second == 1)));
    return OkJson(std::move(result));
}

/// @name Operator へ委ねる型
/// @note 編集の実体 (検証・command の組み立て・コピー) は Operator にある。ここは payload の値を引数へ写す対応だけを持つ。

bool ReadSpriteRenameArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                               const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "path", args, "path");
    CopyString(payload, "sprite", args, "sprite");
    CopyString(payload, "name", args, "name");
    return true;
}

bool ReadSpriteSliceArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                              const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "path", args, "path");
    CopyString(payload, "type", args, "sliceType");
    CopyString(payload, "mode", args, "mode");
    CopyString(payload, "prefix", args, "prefix");
    for (const char* key : {"columns", "rows", "cellWidth", "cellHeight", "offsetX", "offsetY", "paddingX", "paddingY"}) {
        CopyIntIfPresent(payload, key, args, key);
    }
    CopyFloat(payload, "pivotX", args, "pivotX");
    CopyFloat(payload, "pivotY", args, "pivotY");
    CopyBoolIfPresent(payload, "keepEmptyRects", args, "keepEmptyRects");
    return true;
}

bool ReadMotionVectorArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                               const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "texturePath", args, "texturePath");
    CopyString(payload, "materialPath", args, "materialPath");
    for (const char* key : {"columns", "rows", "searchRadius"}) {
        CopyIntIfPresent(payload, key, args, key);
    }
    CopyBoolIfPresent(payload, "loop", args, "loop");
    CopyBoolIfPresent(payload, "rowSequences", args, "rowSequences");
    return true;
}

/// @brief asset.import の payload を引数へ写す。検証は Operator が行う (dryRun は Operator の dryRun 引数が担う)。
bool ReadAssetImportArguments([[maybe_unused]] const editor::EditorContext& ctx, [[maybe_unused]] const EditorOperator& op,
                              const JsonValue& payload, OpArgs& args, [[maybe_unused]] OpResult& err)
{
    CopyString(payload, "src", args, "src");
    CopyString(payload, "dst", args, "dst");
    return true;
}

/// @brief Undo 可能な型。Sprite の編集は .meta の中で完結し Scene を要らない (Sprite Editor と同じ)。VFX のモーションベクター生成も Scene を要らない。
constexpr OperatorBinding ASSET_OPERATOR_BINDINGS[] = {
    {"sprite.rename",              "sprite.rename",              {}, &RegisterSpriteMetaOperators,   nullptr, nullptr, &ReadSpriteRenameArguments},
    {"sprite.slice",               "sprite.slice",               {}, &RegisterSpriteMetaOperators,   nullptr, nullptr, &ReadSpriteSliceArguments},
    {"vfx.generateMotionVectors",  "vfx.generate_motion_vectors", {}, &RegisterMotionVectorOperators, nullptr, nullptr, &ReadMotionVectorArguments},
};

/// @brief 直接実行の型。ファイルのコピーは Undo に載せない。
constexpr OperatorBinding ASSET_COMMAND_BINDINGS[] = {
    {"asset.import", "asset.import", {}, &RegisterAssetImportOperators, nullptr, nullptr, &ReadAssetImportArguments},
};
}

void RegisterAssetHandlers(BusHandlerTable& table)
{
    table.AddQuery("asset.list", [](BusCall& call) { return DoAssetList(call.ctx, call.payload); });
    table.AddQuery("asset.inspect", [](BusCall& call) { return DoAssetInspect(call.ctx, call.payload); });
    table.AddQuery("asset.findUnused", [](BusCall& call) { return DoAssetFindUnused(call.ctx, call.payload); });
    table.AddQuery("asset.thumbnail", [](BusCall& call) { return DoAssetThumbnail(call.ctx, call.payload); });
    table.AddQuery("sprite.list", [](BusCall& call) { return DoSpriteList(call.ctx, call.payload); });
    table.AddQuery("sprite.thumbnail", [](BusCall& call) { return DoSpriteThumbnail(call.ctx, call.payload); });

    AddOperatorCommands(table, ASSET_COMMAND_BINDINGS);
    AddOperatorBuilders(table, ASSET_OPERATOR_BINDINGS);
}

}
