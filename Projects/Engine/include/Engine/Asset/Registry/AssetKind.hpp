/// @file    AssetKind.hpp
/// @brief   アセットのパスから種別 (AssetKind) を引く唯一の判定口と、種別ごとの拡張子の正本表。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace fbzz::asset {

/// @brief 拡張子で見分けるアセット種別。拡張子 1 組につき 1 種別を割り当てる。
/// @note 「プレビューできるテクスチャ」のように種別より狭い・広い問いは、種別への問い合わせ (下の Is... 関数) で表す。
///       呼び出し側で拡張子の文字列を直接比べない。
enum class AssetKind : std::uint8_t {
    Unknown = 0,      ///< 表に無い拡張子 (拡張子なしを含む)。
    Texture,          ///< .meta でインポート設定を持つ通常の画像 (.png .jpg .jpeg .bmp .tga)。
    CompressedTexture,///< GPU へ直接読む圧縮テクスチャ (.dds)。IBL のキューブマップなどで、インポートパイプラインを通さない。
    HdrTexture,       ///< 浮動小数点画像 (.hdr .exr)。
    Icon,             ///< Windows アイコン (.ico)。
    Material,         ///< マテリアル (.mat)。
    PhysicsMaterial,  ///< 物理マテリアル (.physmat)。
    TextureDescriptor,///< テクスチャ記述 (.tex)。
    Model,            ///< インポート原本のモデル (.fbx .obj .gltf .glb)。
    Mesh,             ///< 焼き込み済みメッシュ (.mesh)。
    BakedModel,       ///< 統合モデルバイナリ (.fzasset)。
    Skeleton,         ///< スケルトン (.skel)。
    Terrain,          ///< 地形 (.terrain)。
    TerrainPaint,     ///< 地形ペイント (.terrainpaint)。
    TerrainMix,       ///< 地形ペイントの配合 (.terrainmix)。
    MeshInstances,    ///< メッシュインスタンス集合 (.meshinstances)。
    Animation,        ///< アニメーションクリップ (.anim)。
    AnimatorController, ///< アニメーターコントローラー (.animcontroller)。
    LegacyAnimatorController, ///< 旧形式のコントローラー (.animctrl)。
    AvatarMask,       ///< アバターマスク (.mask)。
    AvatarMaskPreset, ///< アバターマスクのプリセット (.maskpreset)。
    Sequence,         ///< シーケンス (.sequence)。
    Shader,           ///< シェーダーソース (.hlsl .hlsli)。
    CppSource,        ///< C/C++ のソース・ヘッダー (.hpp .cpp .h .c .cc .cxx)。
    Script,           ///< スクリプト (.py .lua .cs)。
    BehaviorTree,     ///< ビヘイビアツリー (.behaviortree)。
    Font,             ///< アウトラインフォント (.ttf .ttc .otf)。
    BitmapFont,       ///< ビットマップフォント (.fnt)。
    Scene,            ///< シーン (.scene)。
    Prefab,           ///< プレファブ (.prefab)。
    Audio,            ///< 音声ファイル (.wav .mp3 .ogg .flac)。
    Synth,            ///< シンセ定義 (.synth)。
    Vfx,              ///< エフェクト (.vfx)。
    VelocityField,    ///< 速度場 (.fga)。
    Fluid,            ///< 流体レシピ (.fluid)。
    Curve,            ///< カーブ (.curve)。
    Gradient,         ///< グラディエント (.gradient)。
    DataFile,         ///< 構造化テキスト (.toml .json .yaml .yml)。
    TextFile,         ///< 文書テキスト (.txt .md .rst)。
    GenericAsset,     ///< 汎用アセット (.asset)。
    DataAsset,        ///< データアセット (.fzdata)。
    Ibl,              ///< IBL 記述 (.ibl)。
    Sprite,           ///< スプライト (.sprite)。
    Pcg,              ///< PCG プロファイル (.pcg)。
    Ragdoll,          ///< ラグドール定義 (.ragdoll)。
    Cloth,            ///< クロス (.cloth)。
    FiberPaint,       ///< 繊維ペイント (.fiberpaint)。
    Waterfall,        ///< 滝の流体クリップ (.wfall)。
    WorldCells,       ///< ワールドセル目録 (.worldcells)。
    Meta,             ///< サイドカー (.meta)。
    COUNT             ///< 種別の数 (番兵)。
};

/// @brief 種別とその拡張子の対応 1 行。
struct AssetKindEntry {
    AssetKind                          kind;       ///< 種別。
    std::string_view                   name;       ///< 診断・テスト表示用の種別名。
    std::array<std::string_view, 6>    extensions; ///< ドット付き小文字の拡張子。空文字列で終わる。
};

/// @brief 種別と拡張子の正本表。拡張子の追加・変更はここだけで行う。
/// @note 1 つの拡張子は 1 種別にだけ現れる (テストで検査する)。
inline constexpr std::array<AssetKindEntry, 49> ASSET_KIND_TABLE{{
    { AssetKind::Texture,                  "Texture",                  { ".png", ".jpg", ".jpeg", ".bmp", ".tga" } },
    { AssetKind::CompressedTexture,        "CompressedTexture",        { ".dds" } },
    { AssetKind::HdrTexture,               "HdrTexture",               { ".hdr", ".exr" } },
    { AssetKind::Icon,                     "Icon",                     { ".ico" } },
    { AssetKind::Material,                 "Material",                 { ".mat" } },
    { AssetKind::PhysicsMaterial,          "PhysicsMaterial",          { ".physmat" } },
    { AssetKind::TextureDescriptor,        "TextureDescriptor",        { ".tex" } },
    { AssetKind::Model,                    "Model",                    { ".fbx", ".obj", ".gltf", ".glb" } },
    { AssetKind::Mesh,                     "Mesh",                     { ".mesh" } },
    { AssetKind::BakedModel,               "BakedModel",               { ".fzasset" } },
    { AssetKind::Skeleton,                 "Skeleton",                 { ".skel" } },
    { AssetKind::Terrain,                  "Terrain",                  { ".terrain" } },
    { AssetKind::TerrainPaint,             "TerrainPaint",             { ".terrainpaint" } },
    { AssetKind::TerrainMix,               "TerrainMix",               { ".terrainmix" } },
    { AssetKind::MeshInstances,            "MeshInstances",            { ".meshinstances" } },
    { AssetKind::Animation,                "Animation",                { ".anim" } },
    { AssetKind::AnimatorController,       "AnimatorController",       { ".animcontroller" } },
    { AssetKind::LegacyAnimatorController, "LegacyAnimatorController", { ".animctrl" } },
    { AssetKind::AvatarMask,               "AvatarMask",               { ".mask" } },
    { AssetKind::AvatarMaskPreset,         "AvatarMaskPreset",         { ".maskpreset" } },
    { AssetKind::Sequence,                 "Sequence",                 { ".sequence" } },
    { AssetKind::Shader,                   "Shader",                   { ".hlsl", ".hlsli" } },
    { AssetKind::CppSource,                "CppSource",                { ".hpp", ".cpp", ".h", ".c", ".cc", ".cxx" } },
    { AssetKind::Script,                   "Script",                   { ".py", ".lua", ".cs" } },
    { AssetKind::BehaviorTree,             "BehaviorTree",             { ".behaviortree" } },
    { AssetKind::Font,                     "Font",                     { ".ttf", ".ttc", ".otf" } },
    { AssetKind::BitmapFont,               "BitmapFont",               { ".fnt" } },
    { AssetKind::Scene,                    "Scene",                    { ".scene" } },
    { AssetKind::Prefab,                   "Prefab",                   { ".prefab" } },
    { AssetKind::Audio,                    "Audio",                    { ".wav", ".mp3", ".ogg", ".flac" } },
    { AssetKind::Synth,                    "Synth",                    { ".synth" } },
    { AssetKind::Vfx,                      "Vfx",                      { ".vfx" } },
    { AssetKind::VelocityField,            "VelocityField",            { ".fga" } },
    { AssetKind::Fluid,                    "Fluid",                    { ".fluid" } },
    { AssetKind::Curve,                    "Curve",                    { ".curve" } },
    { AssetKind::Gradient,                 "Gradient",                 { ".gradient" } },
    { AssetKind::DataFile,                 "DataFile",                 { ".toml", ".json", ".yaml", ".yml" } },
    { AssetKind::TextFile,                 "TextFile",                 { ".txt", ".md", ".rst" } },
    { AssetKind::GenericAsset,             "GenericAsset",             { ".asset" } },
    { AssetKind::DataAsset,                "DataAsset",                { ".fzdata" } },
    { AssetKind::Ibl,                      "Ibl",                      { ".ibl" } },
    { AssetKind::Sprite,                   "Sprite",                   { ".sprite" } },
    { AssetKind::Pcg,                      "Pcg",                      { ".pcg" } },
    { AssetKind::Ragdoll,                  "Ragdoll",                  { ".ragdoll" } },
    { AssetKind::Cloth,                    "Cloth",                    { ".cloth" } },
    { AssetKind::FiberPaint,               "FiberPaint",               { ".fiberpaint" } },
    { AssetKind::Waterfall,                "Waterfall",                { ".wfall" } },
    { AssetKind::WorldCells,               "WorldCells",               { ".worldcells" } },
    { AssetKind::Meta,                     "Meta",                     { ".meta" } },
}};

static_assert(ASSET_KIND_TABLE.size() + 1 == static_cast<std::size_t>(AssetKind::COUNT),
              "AssetKind と ASSET_KIND_TABLE の行数が合っていない (Unknown 以外の種別は表に 1 行ずつ要る)");

namespace detail {

/// @brief ASCII の大小文字を無視して 2 つの文字列が等しいか返す。
[[nodiscard]] constexpr bool EqualsIgnoreAsciiCase(std::string_view text, std::string_view lowerReference)
{
    if (text.size() != lowerReference.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != lowerReference[i]) {
            return false;
        }
    }
    return true;
}

} // namespace detail

/// @brief ドット付きの拡張子から種別を返す。
/// @param[in] extension ".png" のようなドット付き拡張子。大小文字は区別しない。
/// @return 表にある拡張子なら対応する種別。空・ドットなし・表に無い拡張子は AssetKind::Unknown。
[[nodiscard]] constexpr AssetKind ClassifyAssetExtension(std::string_view extension)
{
    if (extension.size() < 2 || extension.front() != '.') {
        return AssetKind::Unknown;
    }
    for (const AssetKindEntry& entry : ASSET_KIND_TABLE) {
        for (const std::string_view candidate : entry.extensions) {
            if (candidate.empty()) {
                break;
            }
            if (detail::EqualsIgnoreAsciiCase(extension, candidate)) {
                return entry.kind;
            }
        }
    }
    return AssetKind::Unknown;
}

/// @brief パス (またはファイル名) の末尾の拡張子から種別を返す。アセット種別を知りたい箇所の唯一の入口。
/// @param[in] path 区切りは '/' と '\\' のどちらでもよい。ファイルの実在は調べない。
/// @return 最後の '.' 以降を ClassifyAssetExtension に渡した結果。拡張子の無いパス・先頭が '.' だけのファイル名・
///         最後の区切りより前にだけ '.' があるパスは AssetKind::Unknown (std::filesystem::path::extension と同じ扱い)。
/// @note "Foo.png.meta" は最後の拡張子で判定するので Meta になる。
[[nodiscard]] constexpr AssetKind ClassifyAssetPath(std::string_view path)
{
    const std::size_t separator = path.find_last_of("/\\");
    const std::size_t nameStart = separator == std::string_view::npos ? 0 : separator + 1;
    const std::string_view name = path.substr(nameStart);
    const std::size_t dot = name.find_last_of('.');
    if (dot == std::string_view::npos || dot == 0) {
        return AssetKind::Unknown;
    }
    return ClassifyAssetExtension(name.substr(dot));
}

/// @brief 種別に属するドット付き小文字の拡張子を、表の順に返す。
/// @param[in] kind 調べる種別。Unknown と COUNT は空を返す。
/// @return 表の行にある拡張子の並び (終端の空要素は含まない)。
[[nodiscard]] constexpr std::span<const std::string_view> SupportedExtensions(AssetKind kind)
{
    for (const AssetKindEntry& entry : ASSET_KIND_TABLE) {
        if (entry.kind != kind) {
            continue;
        }
        std::size_t count = 0;
        while (count < entry.extensions.size() && !entry.extensions[count].empty()) {
            ++count;
        }
        return std::span<const std::string_view>(entry.extensions.data(), count);
    }
    return {};
}

/// @brief 種別名を返す。診断・テスト表示用。
[[nodiscard]] constexpr std::string_view AssetKindName(AssetKind kind)
{
    for (const AssetKindEntry& entry : ASSET_KIND_TABLE) {
        if (entry.kind == kind) {
            return entry.name;
        }
    }
    return "Unknown";
}

/// @name 種別への問い合わせ
/// 「種別より広い・狭い」判定は拡張子ではなくここに集める。
/// @{

/// @brief 画像として読み込めるファイル (通常画像・圧縮テクスチャ・HDR 画像) か。Icon は含まない。
[[nodiscard]] constexpr bool IsImageSourceKind(AssetKind kind)
{
    return kind == AssetKind::Texture || kind == AssetKind::CompressedTexture || kind == AssetKind::HdrTexture;
}

/// @brief .meta サイドカーでインポート設定を持つ画像 (通常画像と HDR 画像) か。.dds と .ico は含まない。
[[nodiscard]] constexpr bool IsImportableImageKind(AssetKind kind)
{
    return kind == AssetKind::Texture || kind == AssetKind::HdrTexture;
}

/// @brief ResourceManager がサムネイル・プレビュー用に直接読める画像 (通常画像・圧縮テクスチャ・.ico) か。HDR は含まない。
[[nodiscard]] constexpr bool IsPreviewableTextureKind(AssetKind kind)
{
    return kind == AssetKind::Texture || kind == AssetKind::CompressedTexture || kind == AssetKind::Icon;
}

/// @brief フォントファイル (アウトライン) か。
[[nodiscard]] constexpr bool IsOutlineFontKind(AssetKind kind)
{
    return kind == AssetKind::Font;
}

/// @brief メッシュを持つ種別 (インポート原本のモデルと焼き込み済み .mesh) か。
[[nodiscard]] constexpr bool IsMeshLikeKind(AssetKind kind)
{
    return kind == AssetKind::Model || kind == AssetKind::Mesh;
}

/// @brief InstanceSet として扱い得るデータ系の種別 (.fzdata .terrainpaint .meshinstances) か。
[[nodiscard]] constexpr bool IsInstanceSetCandidateKind(AssetKind kind)
{
    return kind == AssetKind::DataAsset || kind == AssetKind::TerrainPaint || kind == AssetKind::MeshInstances;
}

/// @}

} // namespace fbzz::asset
