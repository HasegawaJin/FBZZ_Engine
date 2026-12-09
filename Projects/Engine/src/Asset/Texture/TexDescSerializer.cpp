/// @file    TexDescSerializer.cpp
/// @brief   .tex TOML descriptor の読み書き。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Registry/MetaFile.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/Fnv1a.hpp>
#include <Engine/Serialization/ReflectorFields.hpp>
#include <Engine/Serialization/TomlReflector.hpp>
#include <toml++/toml.hpp>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <sstream>

namespace fbzz::asset {

namespace {

std::uint64_t HashSpriteIdentity(std::string_view value, std::uint64_t seed)
{
    std::uint64_t hash = seed;
    for (const unsigned char c : value) {
        hash ^= c;
        hash *= ::fbzz::util::FNV1A_64_PRIME;
    }
    return hash;
}

/// @brief ID を持たない旧 .meta へ、パス・名前・並び順から再現可能な ID を割り当てる。
/// @note 読み込みのたびにランダム ID を作ると、移行保存前に生成した参照が次回起動で切れる。
std::string MakeSpriteId(
    std::string_view assetIdentity, std::string_view name, std::size_t index)
{
    std::string key(assetIdentity);
    key.push_back('|');
    key.append(name);
    key.push_back('|');
    key.append(std::to_string(index));
    const std::uint64_t high = HashSpriteIdentity(key, ::fbzz::util::FBZZ_STABLE_HASH_BASIS);
    const std::uint64_t low = HashSpriteIdentity(key, ::fbzz::util::FNV1A_64_PRIME);
    char buffer[40];
    std::snprintf(buffer, sizeof(buffer), "sprite-%016llx%016llx",
        static_cast<unsigned long long>(high),
        static_cast<unsigned long long>(low));
    return buffer;
}

const char* MipFilterToStr(MipFilter f) {
    switch (f) {
    case MipFilter::Box:
        return "Box";
    case MipFilter::Kaiser:
        return "Kaiser";
    case MipFilter::Lanczos:
        return "Lanczos";
    }
    return "Kaiser";
}

MipFilter StrToMipFilter(std::string_view s) {
    if (s == "Box") {
        return MipFilter::Box;
    }
    if (s == "Lanczos") {
        return MipFilter::Lanczos;
    }
    return MipFilter::Kaiser;
}

const char* AlphaModeToStr(AlphaMode a) {
    switch (a) {
    case AlphaMode::Straight:
        return "Straight";
    case AlphaMode::Premultiplied:
        return "Premultiplied";
    case AlphaMode::None:
        return "None";
    }
    return "Straight";
}

AlphaMode StrToAlphaMode(std::string_view s) {
    if (s == "Premultiplied") {
        return AlphaMode::Premultiplied;
    }
    if (s == "None") {
        return AlphaMode::None;
    }
    return AlphaMode::Straight;
}

const char* SpriteModeToStr(SpriteMode mode)
{
    return mode == SpriteMode::Multiple ? "Multiple" : "Single";
}

SpriteMode StrToSpriteMode(std::string_view text)
{
    return text == "Multiple" ? SpriteMode::Multiple : SpriteMode::Single;
}

/// @brief [texture].sprites の 1 要素のキーを宣言する。読み込みと書き出しで共用する。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in,out] sprite    読み書きする Sprite 矩形。
/// @note 値の範囲の整理と ID の補完は含めない。読み込み後は FinishSprites が行う。
void ReflectSpriteRect(scene::IReflector& reflector, SpriteRect& sprite)
{
    reflector.Field("id", sprite.id);
    reflector.Field("name", sprite.name);
    reflector.UInt32Field("x", sprite.x);
    reflector.UInt32Field("y", sprite.y);
    reflector.UInt32Field("width", sprite.width);
    reflector.UInt32Field("height", sprite.height);
    reflector.Field("pivot_x", sprite.pivotX);
    reflector.Field("pivot_y", sprite.pivotY);
    reflector.Field("border_left", sprite.borderLeft);
    reflector.Field("border_top", sprite.borderTop);
    reflector.Field("border_right", sprite.borderRight);
    reflector.Field("border_bottom", sprite.borderBottom);
}

/// @brief [texture] テーブルのキーを宣言する。キー名・型の定義はここだけ。
/// @param[in]     reflector 読み書きに使うリフレクタ。
/// @param[in,out] s         読み書きするインポート設定。
/// @note sprite_mode / pixels_per_unit / sprites は常に宣言する。Sprite でない型の保存では SaveSettingsTable が書かない。
void ReflectTextureImportSettings(scene::IReflector& reflector, TextureImportSettings& s)
{
    util::NamedEnumField(reflector, "type", s.type, [](TextureType v) { return TEXTURE_TYPE_TABLE.ToString(v, "color"); }, [](std::string_view v) { return TEXTURE_TYPE_TABLE.FromStringOr(v, TextureType::Color); });
    reflector.Field("srgb", s.srgb);
    util::NamedEnumField(reflector, "compression", s.compression, [](TextureCompression v) { return TEXTURE_COMPRESSION_TABLE.ToString(v, "Auto"); }, [](std::string_view v) { return TEXTURE_COMPRESSION_TABLE.FromStringOr(v, TextureCompression::Auto); });
    util::IntegralField(reflector, "compression_quality", s.compressionQuality);
    reflector.Field("mipmaps", s.mipmaps);
    util::NamedEnumField(reflector, "mip_filter", s.mipFilter, MipFilterToStr, StrToMipFilter);
    reflector.Field("mip_sharpen", s.mipSharpen);
    reflector.Field("mip_bias", s.mipBias);
    reflector.Field("normalize_mipmaps", s.normalizeMipmaps);
    reflector.Field("flip_green", s.flipGreen);
    reflector.UInt32Field("max_size", s.maxSize);
    util::NamedEnumField(reflector, "wrap_u", s.wrapU, [](TextureWrap v) { return TEXTURE_WRAP_TABLE.ToString(v, "Repeat"); }, [](std::string_view v) { return TEXTURE_WRAP_TABLE.FromStringOr(v, TextureWrap::Repeat); });
    util::NamedEnumField(reflector, "wrap_v", s.wrapV, [](TextureWrap v) { return TEXTURE_WRAP_TABLE.ToString(v, "Repeat"); }, [](std::string_view v) { return TEXTURE_WRAP_TABLE.FromStringOr(v, TextureWrap::Repeat); });
    util::NamedEnumField(reflector, "filter", s.filter, [](TextureFilter v) { return TEXTURE_FILTER_TABLE.ToString(v, "Trilinear"); }, [](std::string_view v) { return TEXTURE_FILTER_TABLE.FromStringOr(v, TextureFilter::Trilinear); });
    reflector.UInt32Field("aniso", s.anisoLevel);
    util::NamedEnumField(reflector, "alpha_mode", s.alphaMode, AlphaModeToStr, StrToAlphaMode);
    reflector.Field("alpha_dither", s.alphaDither);
    util::NamedEnumField(reflector, "sprite_mode", s.spriteMode, SpriteModeToStr, StrToSpriteMode);
    reflector.Field("pixels_per_unit", s.pixelsPerUnit);
    util::ObjectListField(reflector, "sprites", s.sprites, ReflectSpriteRect);
}

/// @brief 読み込み後の段階。Sprite 矩形の範囲を整え、名前の無い要素を捨て、ID の無い要素へ再現可能な ID を振る。
/// @param[in,out] s              読み込んだインポート設定。
/// @param[in]     spriteIdentity ID 補完の種 ([meta] guid、無ければファイルパス)。
void FinishLoadedSettings(TextureImportSettings& s, std::string_view spriteIdentity)
{
    s.pixelsPerUnit = std::max(0.001f, s.pixelsPerUnit);
    std::vector<SpriteRect> kept;
    for (SpriteRect& sprite : s.sprites) {
        if (sprite.name.empty()) {
            continue;
        }
        sprite.pivotX = std::clamp(sprite.pivotX, 0.0f, 1.0f);
        sprite.pivotY = std::clamp(sprite.pivotY, 0.0f, 1.0f);
        sprite.borderLeft = std::max(0.0f, sprite.borderLeft);
        sprite.borderTop = std::max(0.0f, sprite.borderTop);
        sprite.borderRight = std::max(0.0f, sprite.borderRight);
        sprite.borderBottom = std::max(0.0f, sprite.borderBottom);
        if (sprite.id.empty()) {
            sprite.id = MakeSpriteId(spriteIdentity, sprite.name, kept.size());
        }
        kept.push_back(std::move(sprite));
    }
    s.sprites = std::move(kept);
}

/// @brief 書き出し前の段階。Sprite 型で矩形が空なら元画像名の 1 枚を足し、ID の無い矩形へ ID を振る。
/// @param[in,out] s              書き出すインポート設定の複製。
/// @param[in]     sourcePath     元画像パス (既定の Sprite 名に使う)。
/// @param[in]     spriteIdentity ID 補完の種。
/// @param[in]     absPath        警告表示用の .meta パス。
void PrepareSettingsForSave(TextureImportSettings& s, const std::string& sourcePath,
                            std::string_view spriteIdentity, const std::string& absPath)
{
    if (!IsSpriteTexture(s.type) && s.sprites.empty()) {
        return;
    }
    if (s.sprites.empty()) {
        SpriteRect sprite;
        sprite.name = util::path_util::ToUtf8(
            util::path_util::FromUtf8(sourcePath).stem());
        if (sprite.name.empty()) {
            sprite.name = "Sprite";
        }
        s.sprites.push_back(std::move(sprite));
    }

    // 名前は「別名キー」なので、テクスチャ内で一意でなければ参照が曖昧になる。
    // 直すのは編集側 (Sprite Editor) の仕事なので、ここでは黙って書き換えず報告だけする。
    for (std::size_t i = 0; i < s.sprites.size(); ++i) {
        for (std::size_t j = i + 1; j < s.sprites.size(); ++j) {
            if (s.sprites[i].name.empty() || s.sprites[i].name != s.sprites[j].name) {
                continue;
            }
            FBZZ_LOG_WARN("TexDescSerializer: duplicated sprite name '%s' in [%s]. "
                          "A reference written by name cannot tell which one it means.",
                          s.sprites[i].name.c_str(), absPath.c_str());
            break;
        }
    }

    for (std::size_t index = 0; index < s.sprites.size(); ++index) {
        SpriteRect& sprite = s.sprites[index];
        if (sprite.id.empty()) {
            sprite.id = MakeSpriteId(spriteIdentity, sprite.name, index);
        }
    }
}

/// @brief 整えたインポート設定を [texture] テーブルへ書き出す。
/// @note 型を一時的に変えても切り抜いた矩形と永続 ID は著作データとして残すため、Sprite 型でなく矩形も空のときだけ Sprite 用のキーを書かない。
toml::table SaveSettingsTable(TextureImportSettings settings)
{
    toml::table tex;
    util::TomlWriteReflector writer(tex);
    ReflectTextureImportSettings(writer, settings);
    if (!IsSpriteTexture(settings.type) && settings.sprites.empty()) {
        tex.erase("sprite_mode");
        tex.erase("pixels_per_unit");
        tex.erase("sprites");
    }
    return tex;
}

} // namespace

bool TexDescSerializer::Save(const TextureAsset& asset, const std::string& absPath) const
{
    // 既存 .meta の [meta] セクション (guid 等) を先に読む。guid は Sprite ID を
    // 補完する種でもあり、Load 側も [meta] guid を種にしているため、ここで absPath を
    // 種にすると同じ Sprite に別の ID が付き、書いた瞬間に全参照が切れる。
    // guid は AssetDatabase が発行する恒久 ID。テクスチャ設定の保存で消すとこの画像への
    // 参照が全て切れるため、[texture] 以外は必ず残す。
    toml::table root;
    std::string spriteIdentity = absPath;
    std::string existing;
    if (util::file_io::ReadText(absPath, existing)) {
        std::istringstream iss(existing);
        const auto parsed = toml::parse(iss);
        if (parsed) {
            root = parsed.table();
            if (const auto* meta = root["meta"].as_table()) {
                if (auto guid = (*meta)["guid"].value<std::string>(); guid && !guid->empty()) {
                    spriteIdentity = *guid;
                }
            }
        }
    }

    // source= は持たない。元画像は `<name>.<ext>.meta` から末尾 `.meta` を除いて導出する。
    TextureImportSettings settings = asset.settings;
    PrepareSettingsForSave(settings, asset.sourcePath, spriteIdentity, absPath);
    root.insert_or_assign("texture", SaveSettingsTable(std::move(settings)));

    std::ostringstream ss;
    ss << root;
    if (!MetaFile::Save(absPath, ss.str())) {
        return false;
    }

    // 書いた本人が共有キャッシュを潰す。書き込み時刻でも気付けるが、
    // 同一秒内の連続 Apply では時刻が動かないことがある。
    InvalidateTextureImportSettings(absPath);
    return true;
}

bool TexDescSerializer::Load(const std::string& absPath, TextureAsset& outAsset) const
{
    std::string text;
    if (!util::file_io::ReadText(absPath, text)) {
        FBZZ_LOG_WARN("TexDescSerializer: cannot read [%s]", absPath.c_str());
        return false;
    }
    std::istringstream iss(text);
    const auto parsed = toml::parse(iss);
    if (!parsed) {
        FBZZ_LOG_ERROR("TexDescSerializer: TOML parse failed [%s]", absPath.c_str());
        return false;
    }
    const auto& tbl = parsed.table();
    const auto* tex = tbl["texture"].as_table();
    if (!tex) {
        // guid のみの .meta ([meta] セクションだけ) は正当な形式。
        // テクスチャ設定なし = デフォルト適用なので、エラーではなく静かに false を返す。
        return false;
    }

    // sourcePath はサイドカーには書かれない。呼び出し元 (ImageImporter) が元画像パスを設定する。
    TextureImportSettings& s = outAsset.settings;
    const std::string spriteIdentity = tbl["meta"]["guid"].value<std::string>()
        .value_or(absPath);

    // 既定値は型ごとに違うため、type だけ先に読んで既定値を入れてから全キーを読む。
    util::TomlReadReflector typeReader(*tex);
    TextureType type = s.type;
    util::NamedEnumField(typeReader, "type", type, [](TextureType v) { return TEXTURE_TYPE_TABLE.ToString(v, "color"); }, [](std::string_view v) { return TEXTURE_TYPE_TABLE.FromStringOr(v, TextureType::Color); });
    s = DefaultSettingsForType(type);

    util::TomlReadReflector reader(*tex);
    ReflectTextureImportSettings(reader, s);
    FinishLoadedSettings(s, spriteIdentity);
    return true;
}

bool TexDescSerializer::ResolveSourcePath(
    std::string_view texturePath, std::string& outSourcePath)
{
    outSourcePath.clear();
    if (texturePath.empty()) {
        return false;
    }

    std::string inputPath;
    std::string spriteName;
    (void)ParseSpriteReference(texturePath, inputPath, spriteName);

    // 生画像は既存パスをそのままロードする。
    if (!IsMetaSidecarPath(inputPath)) {
        outSourcePath = inputPath;
        return true;
    }

    // 二重拡張子サイドカー: `Foo.png.meta` から末尾 `.meta` を除いた `Foo.png` が元画像。
    // source= を持たず、ファイル名だけで元画像を一意に導出する (TOML パース不要で高速)。
    outSourcePath = inputPath.substr(0, inputPath.size() - std::string_view(META_EXTENSION).size());

    // メタの入れ子 ("Foo.meta.meta") や拡張子なしは不正。元画像拡張子が再び .meta なら失敗させる。
    const std::string sourceExtension = util::path_util::GetExtension(outSourcePath);
    if (sourceExtension.empty() || IsMetaSidecarPath(outSourcePath)) {
        FBZZ_LOG_ERROR("TexDescSerializer: invalid .meta source path [%s]", inputPath.c_str());
        outSourcePath.clear();
        return false;
    }
    return true;
}

} // namespace fbzz::asset
