/// @file    TextureAsset.cpp
/// @brief   テクスチャアセットの読み込みとインポート設定の適用。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::asset {

namespace {

constexpr std::string_view kSpriteMarker = "::sprite::";

/// @brief IsTextureSrgb が、参照先のファイルまで確かめずに前の答えを返してよい時間。
constexpr std::chrono::milliseconds SRGB_RECHECK_INTERVAL{250};

/// .meta 1 件の解析結果と、ID / 名前からの索引。シート 1 枚に 272 コマ入ることがあり、
/// 線形探索を毎ドロー走らせると «文字列比較 272 回 × 描画対象数» になる。読むのは
/// 1 回きりなので索引もそのとき作る。
struct CachedMeta {
    std::filesystem::file_time_type writeTime{};
    bool                            valid = false; ///< 解析に成功したか。
    TextureImportSettings           settings; ///< .meta から読んだ import 設定。
    std::unordered_map<std::string, std::size_t> byId; ///< Sprite の ID から sprites の添字を引く索引。
    std::unordered_map<std::string, std::size_t> byName; ///< Sprite の名前から sprites の添字を引く索引。
};

std::mutex& MetaCacheMutex()
{
    // .meta キャッシュ (MetaCache) と「壊れた参照の報告済み集合」(BrokenSpriteReports) と「sRGB かどうかの答え」(SrgbAnswers) を守るミューテックスを返す。
    // 呼ばれるスレッド: 限定しない (Sprite 参照の解決は複数の箇所から呼ばれるので、どのスレッドから来ても安全なようにロックで守る)。
    // 関数内 static にしているのは、静的初期化順の問題を避けるため。C++11 以降、関数内 static の初期化は最初の呼び出しで 1 回だけ、スレッドセーフに行われる。
    // 用語: データ競合とは、2 つ以上のスレッドが同じメモリを同期なしに触り、少なくとも 1 つが書き込みであること。C++ では未定義動作になる。
    // このミューテックスが守るのは MetaCache と BrokenSpriteReports と SrgbAnswers の 3 つ。
    // どれも unordered_map / unordered_set で、読むだけの操作 (find) でも別スレッドの insert / erase と重なると再ハッシュ中の表を辿って壊れるため、読み書きとも同じロックで直列化する。
    // ロックは 1 つだけで、他のロックと同時には取らないので、取る順序の決まりは無い (デッドロックしない)。
    static std::mutex mutex;
    return mutex;
}

std::unordered_map<std::string, CachedMeta>& MetaCache()
{
    static std::unordered_map<std::string, CachedMeta> cache;
    return cache;
}

/// 壊れた参照は解決のたび (= 毎フレーム) に通るため、同じ参照は 1 度だけ報告する。
/// AssetManager の guid 参照と同じ方針 (Console のリングバッファを埋めない)。
std::unordered_set<std::string>& BrokenSpriteReports()
{
    static std::unordered_set<std::string> reported;
    return reported;
}

/// @brief IsTextureSrgb の前の答え。
struct SrgbAnswer {
    bool srgb = false; ///< 前の答え。
    std::chrono::steady_clock::time_point checkedAt; ///< ファイルまで確かめた時刻。
};

/// @brief 参照の文字列から、IsTextureSrgb の前の答えを引く表。
std::unordered_map<std::string, SrgbAnswer>& SrgbAnswers()
{
    static std::unordered_map<std::string, SrgbAnswer> answers;
    return answers;
}

/// 元画像パス / Sprite 参照 / .meta パスのどれを渡しても .meta の実パスを返す。呼ぶ側は
/// «今持っている文字列» を渡すだけにしたいため 3 種類を受ける。ここで受けないと、
/// 書き込んだ側が `.meta.meta` を作るような取り違えが起きる。
std::string TextureMetaPathFromAnyRef(std::string_view texturePathOrRef)
{
    std::string texturePath;
    std::string token;
    (void)ParseSpriteReference(texturePathOrRef, texturePath, token);
    if (texturePath.empty()) {
        return {};
    }
    // GUID 参照に .meta を付ける前に実画像へ解決する。後付けすると GUID 解決が
    // 画像本体を返し、取り込み設定を読めなくなる。
    texturePath = AssetManager::ResolveAssetPath(texturePath);
    if (texturePath.empty()) {
        return {};
    }
    if (!texturePath.ends_with(META_EXTENSION)) {
        return MetaSidecarPath(texturePath);
    }
    return texturePath;
}

/// 呼び出し側は MetaCacheMutex() を保持していること。
const CachedMeta* AcquireMeta(const std::string& metaPath)
{
    // .meta のキャッシュを引き、更新日時が変わっていれば読み直して返す。
    // 呼ばれるスレッド: 任意。ただし必ず MetaCacheMutex() を取った呼び出し側から (この関数自身はロックを取らない)。
    // 返すポインターはキャッシュの要素を指す。呼び出し側がロックを手放した後に使うと、別スレッドの Invalidate や再読み込みで消され得るので、ロックを持っている間だけ使うこと。
    // unordered_map は要素の挿入で他の要素のアドレスが変わらない (ノード型) ので、ロック中なら途中の挿入でポインターが無効にならない。
    if (metaPath.empty()) {
        return nullptr;
    }

    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(
        util::path_util::FromUtf8(metaPath), ec);

    // 読めなかった場合の writeTime は既定値。「無いまま」も同じ値で一致するので、
    //       存在しない .meta を毎フレーム開き直さずに済む。
    auto& cache = MetaCache();
    const auto found = cache.find(metaPath);
    if (found != cache.end() && found->second.writeTime == writeTime) {
        return &found->second;
    }

    CachedMeta entry;
    entry.writeTime = writeTime;
    if (!ec) {
        TextureAsset asset;
        const TexDescSerializer serializer;
        entry.valid = serializer.Load(metaPath, asset);
        if (entry.valid) {
            entry.settings = std::move(asset.settings);
        }
    }
    for (std::size_t i = 0; i < entry.settings.sprites.size(); ++i) {
        const SpriteRect& sprite = entry.settings.sprites[i];
        if (!sprite.id.empty()) {
            entry.byId.emplace(sprite.id, i);
        }
        if (!sprite.name.empty()) {
            entry.byName.emplace(sprite.name, i);
        }
    }
    // 読み直したなら、この .meta 由来の «壊れている» 報告も出し直させる。
    //       直したのに Console が沈黙したままだと、直った確認ができない。
    if (found != cache.end()) {
        // BrokenSpriteReports も同じロックで守られているので、ここで触ってよい (呼び出し側が MetaCacheMutex を保持している)。
        BrokenSpriteReports().clear();
    }

    return &(cache[metaPath] = std::move(entry));
}

/// 索引付きの検索。ID を先に見る (FindSprite と同じ順序)。
const SpriteRect* FindInMeta(const CachedMeta& meta, const std::string& token, bool& outById)
{
    if (const auto byId = meta.byId.find(token); byId != meta.byId.end()) {
        outById = true;
        return &meta.settings.sprites[byId->second];
    }
    if (const auto byName = meta.byName.find(token); byName != meta.byName.end()) {
        outById = false;
        return &meta.settings.sprites[byName->second];
    }
    return nullptr;
}

void ReportBrokenSprite(std::string_view reference, const char* reason)
{
    // 壊れた Sprite 参照を 1 回だけ警告する。呼び出し側は MetaCacheMutex() を保持していること。
    // 保持していないと、別スレッドの BrokenSpriteReports().clear() と insert が重なって集合が壊れる。
    if (!BrokenSpriteReports().insert(std::string(reference)).second) {
        return;
    }
    FBZZ_LOG_WARN("Sprite reference is broken [%.*s]\n  %s"
                  "\n  Re-slicing in the Sprite Editor may change the IDs"
                  " (Slice > Delete Existing).",
                  static_cast<int>(reference.size()), reference.data(), reason);
}

/// @brief IsTextureSrgb の答えを、参照先と .meta をファイルまで確かめて求める。
/// @param[in] texturePathOrRef 空でない画像の参照。
bool ReadTextureSrgb(std::string_view texturePathOrRef)
{
    const std::string metaPath = TextureMetaPathFromAnyRef(texturePathOrRef);
    if (metaPath.empty()) {
        return true;
    }
    {
        // srgb の値を写し終えるまでロックを持つ。meta はキャッシュの要素を指すので、ロックの外へ持ち出さない。
        const std::lock_guard lock(MetaCacheMutex());
        const CachedMeta* meta = AcquireMeta(metaPath);
        if (meta != nullptr && meta->valid) {
            return meta->settings.srgb;
        }
    }
    // .meta に設定が無い素材は、インポーターと同じ推定に従う (色テクスチャなら sRGB)。
    const std::string sourcePath = metaPath.substr(0, metaPath.size() - std::string_view(META_EXTENSION).size());
    return DefaultSettingsForType(GuessTextureType(util::path_util::GetFilename(sourcePath))).srgb;
}

} // namespace

TextureImportSettings DefaultSettingsForType(TextureType type)
{
    const TextureTypeTraits& traits = GetTextureTypeTraits(type);
    TextureImportSettings s;
    s.type             = type;
    s.srgb             = traits.defaultSrgb;
    // Color の Auto はアルファの有無に応じた BC1 または BC3。
    s.compression      = traits.defaultCompression;
    s.mipmaps          = traits.defaultMipmaps;
    s.mipFilter        = traits.defaultMipFilter;
    s.normalizeMipmaps = traits.defaultNormalizeMipmaps;
    s.filter           = traits.defaultFilter;
    // UI / Sprite は矩形境界からの色漏れを防ぐため Clamp。
    if (traits.defaultClampWrap) {
        s.wrapU = TextureWrap::Clamp;
        s.wrapV = TextureWrap::Clamp;
    }
    s.anisoLevel       = traits.defaultAnisoLevel;
    s.flipGreen        = false;
    return s;
}

renderer::TextureMipSettings ToTextureMipSettings(const TextureImportSettings& settings, const std::string& sourcePath)
{
    renderer::TextureMipSettings result;
    result.enabled = settings.mipmaps;
    result.srgb = settings.srgb;

    // DDS は焼いたときの大きさのまま使う。取り込み設定に項目が出ないうえ、ライトマップのように決まった大きさを前提に読む素材がある。
    if (ClassifyAssetPath(sourcePath) != AssetKind::CompressedTexture) {
        result.maxSize = settings.maxSize;
    }

    // 緑の反転は読み込みのたびに RGBA8 の画素へかける。圧縮済みの画素には適用できない。
    const bool compress = settings.compression == TextureCompression::BC7 && !settings.flipGreen
        && renderer::SupportsAutomaticTextureMips(sourcePath);
    if (!compress) {
        return result;
    }
    result.format = renderer::TexturePixelFormat::BC7;

    // 速い変換で許すずれ。Fast は変換し直さず、High は色を見分けるシェーダーが使う絵でも塗り分けが崩れない幅にする。
    switch (settings.compressionQuality) {
    case CompQuality::Fast:
        result.compressionTolerance = 255;
        break;
    case CompQuality::Normal:
        result.compressionTolerance = 24;
        break;
    case CompQuality::High:
        result.compressionTolerance = 6;
        break;
    }
    return result;
}

TextureType GuessTextureType(std::string_view filename)
{
    // ファイル名末尾のステムを小文字で検索する。
    //       例: "wall_n.png" → stem = "wall_n" → Normal
    std::string lower;
    lower.reserve(filename.size());
    for (char c : filename) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }

    // 拡張子を除く
    const auto dotPos = lower.rfind('.');
    std::string_view stem = (dotPos != std::string_view::npos)
        ? std::string_view(lower).substr(0, dotPos)
        : std::string_view(lower);

    // HDR ファイルは拡張子で判定
    if (ClassifyAssetPath(lower) == AssetKind::HdrTexture) {
        return TextureType::HDR;
    }

    // UI 用のヒント。
    if (stem.ends_with("_ui") || stem.ends_with("_icon") ||
        stem.ends_with("_hud") || stem.starts_with("ui_")) {
        return TextureType::UI;
    }

    // 法線マップの接尾辞。
    static constexpr std::string_view kNormalSuffixes[] = {
        "_n", "_nrm", "_normal", "_nmap", "_bump", "_normalmap"
    };
    for (auto& suf : kNormalSuffixes)
        if (stem.ends_with(suf)) {
            return TextureType::Normal;
        }

    // データ用・線形マップの接尾辞（粗さ、金属度、AO、不透明度、マスク、発光マスク）。
    static constexpr std::string_view kDataSuffixes[] = {
        "_r", "_rough", "_roughness",
        "_m", "_metal", "_metallic",
        "_ao", "_occlusion", "_occ",
        "_mask", "_opacity", "_alpha",
        // 変位のサフィックス。
        "_d",
        // 高さのサフィックス。
        "_h",
    };
    for (auto& suf : kDataSuffixes)
        if (stem.ends_with(suf)) {
            return TextureType::Data;
        }

    // 発光色には sRGB を使う。
    if (stem.ends_with("_e") || stem.ends_with("_emissive") || stem.ends_with("_emission")) {
        return TextureType::Color;
    }

    return TextureType::Color;
}

std::string MakeSpriteReference(
    std::string_view texturePath, std::string_view spriteToken)
{
    std::string result(texturePath);
    result.append(kSpriteMarker);
    result.append(spriteToken);
    return result;
}

bool ParseSpriteReference(
    std::string_view reference, std::string& outTexturePath, std::string& outSpriteToken)
{
    const size_t markerPos = reference.find(kSpriteMarker);
    if (markerPos == std::string_view::npos || markerPos == 0
        || markerPos + kSpriteMarker.size() >= reference.size()) {
        outTexturePath.assign(reference);
        outSpriteToken.clear();
        return false;
    }
    outTexturePath.assign(reference.substr(0, markerPos));
    outSpriteToken.assign(reference.substr(markerPos + kSpriteMarker.size()));
    return true;
}

const SpriteRect* FindSprite(
    const TextureImportSettings& settings, std::string_view spriteToken)
{
    if (spriteToken.empty()) {
        return nullptr;
    }
    const auto byId = std::find_if(settings.sprites.begin(), settings.sprites.end(),
        [&](const SpriteRect& sprite) {
            return !sprite.id.empty() && sprite.id == spriteToken;
        });
    if (byId != settings.sprites.end()) {
        return &*byId;
    }

    const auto byName = std::find_if(settings.sprites.begin(), settings.sprites.end(),
        [&](const SpriteRect& sprite) {
            return !sprite.name.empty() && sprite.name == spriteToken;
        });
    return byName != settings.sprites.end() ? &*byName : nullptr;
}

bool GetCachedTextureImportSettings(
    std::string_view texturePathOrRef, TextureImportSettings& outSettings)
{
    // 設定の取得 (読み取りでも AcquireMeta がキャッシュを書き換え得るため排他ロックが要る)。
    // コピー (outSettings = meta->settings) までロックの中で行う。ロックを外してからポインター経由で読むと、他スレッドが同じエントリを作り直して消す恐れがある。
    const std::lock_guard lock(MetaCacheMutex());
    const CachedMeta* meta = AcquireMeta(TextureMetaPathFromAnyRef(texturePathOrRef));
    if (meta == nullptr || !meta->valid) {
        return false;
    }
    outSettings = meta->settings;
    return true;
}

bool IsTextureSrgb(std::string_view texturePathOrRef)
{
    // テクスチャの指定が無ければ白 1 枚で代用される。白はどちらの符号化でも同じ値なので、変換しない。
    if (texturePathOrRef.empty()) {
        return false;
    }

    // 確かめたばかりの参照なら、前の答えを返す。参照先を探して .meta の時刻を見るだけでも、1 回に数十マイクロ秒かかる。
    const std::string reference(texturePathOrRef);
    const auto now = std::chrono::steady_clock::now();
    {
        const std::lock_guard lock(MetaCacheMutex());
        const auto& answers = SrgbAnswers();
        const auto known = answers.find(reference);
        if (known != answers.end() && now - known->second.checkedAt < SRGB_RECHECK_INTERVAL) {
            return known->second.srgb;
        }
    }

    // ReadTextureSrgb が同じロックを取るので、ここでは持たずに呼ぶ。
    const bool srgb = ReadTextureSrgb(texturePathOrRef);
    const std::lock_guard lock(MetaCacheMutex());
    SrgbAnswers().insert_or_assign(reference, SrgbAnswer{srgb, now});
    return srgb;
}

void InvalidateTextureImportSettings(std::string_view texturePathOrRef)
{
    // キャッシュと報告済み集合を一度に空にする。.meta を書き換えた直後など、キャッシュを捨てたいときに呼ばれる。
    // 両方を同じロックの中で消すので、途中の状態 (キャッシュだけ空) を別スレッドが見ることは無い。
    const std::lock_guard lock(MetaCacheMutex());
    MetaCache().erase(TextureMetaPathFromAnyRef(texturePathOrRef));
    // 同じ画像を指す書き方は 1 つではない (パス・GUID・Sprite)。どれも読み直させる。
    SrgbAnswers().clear();
    // 切り直した直後は «壊れている» の判定もやり直す。
    BrokenSpriteReports().clear();
}

std::string LookupSpriteId(std::string_view texturePath, std::string_view spriteToken)
{
    // ID の検索。ポインターではなく文字列のコピーを返しているのは、ロックを手放した後にキャッシュ内を指すポインターを持ち出さないため。
    const std::lock_guard lock(MetaCacheMutex());
    const CachedMeta* meta = AcquireMeta(TextureMetaPathFromAnyRef(texturePath));
    if (meta == nullptr || !meta->valid) {
        return {};
    }
    bool byId = false;
    const SpriteRect* sprite = FindInMeta(*meta, std::string(spriteToken), byId);
    return sprite != nullptr ? sprite->id : std::string{};
}

std::string LookupSpriteName(std::string_view texturePath, std::string_view spriteToken)
{
    // 名前の検索。LookupSpriteId と同様、結果は値のコピーで返し、キャッシュ内への参照を外へ出さない。
    const std::lock_guard lock(MetaCacheMutex());
    const CachedMeta* meta = AcquireMeta(TextureMetaPathFromAnyRef(texturePath));
    if (meta == nullptr || !meta->valid) {
        return {};
    }
    bool byId = false;
    const SpriteRect* sprite = FindInMeta(*meta, std::string(spriteToken), byId);
    return sprite != nullptr ? sprite->name : std::string{};
}

ResolvedSprite ResolveSpriteReference(
    std::string_view reference, float textureWidth, float textureHeight)
{
    ResolvedSprite result;
    result.isSpriteReference =
        ParseSpriteReference(reference, result.texturePath, result.spriteId);

    const bool hasTextureSize = textureWidth > 0.0f && textureHeight > 0.0f;
    // Sprite でない画像の「切り抜き」は画像そのもの。ここを埋めておけば、
    //       呼ぶ側は Sprite かどうかで分岐せずに原寸やタイル寸法を出せる。
    if (hasTextureSize) {
        result.sizePixels = { textureWidth, textureHeight };
    }
    if (!result.isSpriteReference) {
        result.status = SpriteResolveStatus::NotASpriteReference;
        return result;
    }
    // 元画像がまだ読めていないだけ。待てば直るので «壊れている» とは言わない。
    if (!hasTextureSize) {
        result.status = SpriteResolveStatus::TextureSizeUnknown;
        return result;
    }

    // ここから先は .meta キャッシュと報告済み集合を触る。ReportBrokenSprite もロック保持が前提なので、関数の最後 (スコープ終了) までロックを持ち続ける。
    // 上の早期リターンはロックを取る前に済ませてあり、キャッシュを使わない経路で待たされないようにしている。
    const std::lock_guard lock(MetaCacheMutex());
    const CachedMeta* meta = AcquireMeta(TextureMetaPathFromAnyRef(result.texturePath));
    if (meta == nullptr || !meta->valid) {
        result.status = SpriteResolveStatus::MetaMissing;
        ReportBrokenSprite(reference, "Cannot read the source image's .meta (was it imported as a Sprite?)");
        return result;
    }

    bool matchedById = false;
    const SpriteRect* sprite = FindInMeta(*meta, result.spriteId, matchedById);

    // sprites を 1 つも持たない Single Texture は «全面 1 枚» を暗黙で持つ。
    //       画像名で参照できるようにしておかないと、Single だけ参照の書き方が変わる。
    SpriteRect implicitSingle;
    if (sprite == nullptr
        && IsSpriteTexture(meta->settings.type)
        && meta->settings.spriteMode == SpriteMode::Single) {
        implicitSingle.name = util::path_util::ToUtf8(
            util::path_util::FromUtf8(result.texturePath).stem());
        if (implicitSingle.name == result.spriteId) {
            sprite = &implicitSingle;
            result.status = SpriteResolveStatus::ResolvedAsImplicitSingle;
        }
    } else if (sprite != nullptr) {
        result.status = matchedById
            ? SpriteResolveStatus::ResolvedById
            : SpriteResolveStatus::ResolvedByName;
    }

    if (sprite == nullptr) {
        result.status = SpriteResolveStatus::SpriteNotFound;
        ReportBrokenSprite(reference, "No Sprite with this ID / name exists in the .meta.");
        return result;
    }

    // 幅 / 高さ 0 は「画像全体」を意味する (SpriteRect のコメント参照)。
    const float spriteWidth  = sprite->width  > 0 ? static_cast<float>(sprite->width)  : textureWidth;
    const float spriteHeight = sprite->height > 0 ? static_cast<float>(sprite->height) : textureHeight;

    result.uvMin = { static_cast<float>(sprite->x) / textureWidth,
                     static_cast<float>(sprite->y) / textureHeight };
    result.uvMax = { (static_cast<float>(sprite->x) + spriteWidth)  / textureWidth,
                     (static_cast<float>(sprite->y) + spriteHeight) / textureHeight };
    result.border = { sprite->borderLeft, sprite->borderTop,
                      sprite->borderRight, sprite->borderBottom };
    result.sizePixels    = { spriteWidth, spriteHeight };
    result.pivot         = { sprite->pivotX, sprite->pivotY };
    result.pixelsPerUnit = meta->settings.pixelsPerUnit;
    result.displayName   = sprite->name;
    result.resolved      = true;
    return result;
}

} // namespace fbzz::asset
