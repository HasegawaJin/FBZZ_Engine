/// @file    TextureAsset.hpp
/// @brief   テクスチャアセットのランタイム表現とインポート設定。
/// @author  Hasegawa Jin
/// @date    2026-06-18

/// @note .tex TOML descriptor または .png/.dds/.tga 直参照を統一型で扱う。
#pragma once
#include <Engine/Api.hpp>
#include <Core/Util/EnumTable.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Math/LinearAlgebra/Vector2.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace fbzz::renderer { struct TextureMipSettings; }

namespace fbzz::asset {

enum class TextureType        { Color, Normal, Data, HDR, UI, Sprite };
enum class TextureCompression { Auto, BC1, BC3, BC4, BC5, BC6H, BC7, None };
enum class TextureFilter      { Point, Bilinear, Trilinear, Anisotropic };
enum class TextureWrap        { Repeat, Clamp, Mirror, Border };
enum class MipFilter          { Box, Kaiser, Lanczos };
enum class AlphaMode          { Straight, Premultiplied, None };
enum class CompQuality        { Fast, Normal, High };
enum class SpriteMode         { Single, Multiple };

/// @brief TextureCompression を許可集合のビットへ。
constexpr uint32_t TextureCompressionBit(TextureCompression compression) noexcept
{
    return 1u << static_cast<uint32_t>(compression);
}

/// @brief TextureType ごとの性質と既定のインポート設定。種別による分岐・既定値はここから引く。
/// @note Auto / None の圧縮はどの型でも選べるため allowedCompressions には含めない。
struct TextureTypeTraits {
    bool               linearData;          ///< リニアデータ (Normal / Data / HDR)。sRGB 変換もアルファ合成も意味を持たない。
    bool               ldrLinearData;       ///< LDR のリニアデータ (Normal / Data)。HDR は含まない。
    bool               normalMap;           ///< 法線マップ。G 反転・ミップ再正規化の対象。
    bool               hdr;                 ///< HDR (浮動小数) 画像。
    bool               sprite;              ///< 矩形サブアセットを持つ Sprite。
    bool               mipStreamable;       ///< ミップ単位のストリーミング対象になりうるか (UI / Sprite は対象外)。
    uint32_t           allowedCompressions; ///< 明示選択できるブロック圧縮の集合 (TextureCompressionBit の和)。
    bool               defaultSrgb;         ///< 既定の sRGB 読み込み。
    TextureCompression defaultCompression;  ///< 既定の圧縮。
    bool               defaultMipmaps;      ///< 既定でミップを作るか。
    MipFilter          defaultMipFilter;    ///< 既定のミップフィルター。
    bool               defaultNormalizeMipmaps; ///< 既定でミップの法線を再正規化するか。
    TextureFilter      defaultFilter;       ///< 既定のサンプリングフィルター。
    bool               defaultClampWrap;    ///< 既定のラップが Clamp か (false なら Repeat)。
    uint32_t           defaultAnisoLevel;   ///< 既定の異方性レベル。
    const char*        serializedName;      ///< .tex の type へ書く小文字の綴り。ファイル形式の一部なので変えない。
    const char*        displayName;         ///< UI の見出し。
};

/// @brief TextureType の性質表。添字は列挙値。種別の一覧は列挙の定義・名前表とこの表だけに書く。
inline constexpr TextureTypeTraits TEXTURE_TYPE_TRAITS[6] = {
    // linear ldrLin normal hdr    sprite stream allowedCompressions                                                                                                  srgb  compression                 mips  mipFilter          normMip filter                       clamp aniso
    /* Color  */ {false, false, false, false, false, true,  TextureCompressionBit(TextureCompression::BC1) | TextureCompressionBit(TextureCompression::BC3) | TextureCompressionBit(TextureCompression::BC7), true,  TextureCompression::Auto, true,  MipFilter::Kaiser, false, TextureFilter::Anisotropic, false, 8, "color", "Color"},
    /* Normal */ {true,  true,  true,  false, false, true,  TextureCompressionBit(TextureCompression::BC5) | TextureCompressionBit(TextureCompression::BC7),                                                   false, TextureCompression::BC5,  true,  MipFilter::Kaiser, true,  TextureFilter::Anisotropic, false, 8, "normal", "Normal"},
    /* Data   */ {true,  true,  false, false, false, true,  TextureCompressionBit(TextureCompression::BC4) | TextureCompressionBit(TextureCompression::BC5) | TextureCompressionBit(TextureCompression::BC7), false, TextureCompression::BC4,  true,  MipFilter::Box,    false, TextureFilter::Bilinear,    false, 1, "data", "Data"},
    /* HDR    */ {true,  false, false, true,  false, true,  TextureCompressionBit(TextureCompression::BC6H),                                                                                                  false, TextureCompression::BC6H, true,  MipFilter::Kaiser, false, TextureFilter::Trilinear,   false, 1, "hdr", "HDR"},
    /* UI     */ {false, false, false, false, false, false, TextureCompressionBit(TextureCompression::BC1) | TextureCompressionBit(TextureCompression::BC3) | TextureCompressionBit(TextureCompression::BC7), true,  TextureCompression::BC3,  false, MipFilter::Kaiser, false, TextureFilter::Bilinear,    true,  1, "ui", "UI"},
    /* Sprite */ {false, false, false, false, true,  false, TextureCompressionBit(TextureCompression::BC1) | TextureCompressionBit(TextureCompression::BC3) | TextureCompressionBit(TextureCompression::BC7), true,  TextureCompression::BC3,  false, MipFilter::Kaiser, false, TextureFilter::Bilinear,    true,  1, "sprite", "Sprite"},
};

/// @brief TextureType の名前表。保存名・表示名は TEXTURE_TYPE_TRAITS の serializedName / displayName から作る。
/// @note 手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<TextureType, 6> TEXTURE_TYPE_TABLE{
    util::EntriesFromTraits<TextureType>(TEXTURE_TYPE_TRAITS)};

/// @brief 指定テクスチャ型の性質を返す。
constexpr const TextureTypeTraits& GetTextureTypeTraits(TextureType type) noexcept
{
    return TEXTURE_TYPE_TRAITS[static_cast<std::size_t>(type)];
}
/// @brief Sprite 型か。
constexpr bool IsSpriteTexture(TextureType type) noexcept { return GetTextureTypeTraits(type).sprite; }

static_assert(static_cast<int>(TextureType::Color) == 0 && static_cast<int>(TextureType::Normal) == 1
    && static_cast<int>(TextureType::Data) == 2 && static_cast<int>(TextureType::HDR) == 3
    && static_cast<int>(TextureType::UI) == 4 && static_cast<int>(TextureType::Sprite) == 5,
    "TextureType enumerator values must match what .tex files store");
static_assert(std::string_view(TEXTURE_TYPE_TRAITS[0].serializedName) == "color"
    && std::string_view(TEXTURE_TYPE_TRAITS[1].serializedName) == "normal"
    && std::string_view(TEXTURE_TYPE_TRAITS[2].serializedName) == "data"
    && std::string_view(TEXTURE_TYPE_TRAITS[3].serializedName) == "hdr"
    && std::string_view(TEXTURE_TYPE_TRAITS[4].serializedName) == "ui"
    && std::string_view(TEXTURE_TYPE_TRAITS[5].serializedName) == "sprite", "Do not change the serialized type names of .tex");
static_assert(std::string_view(TEXTURE_TYPE_TRAITS[0].displayName) == "Color" && std::string_view(TEXTURE_TYPE_TRAITS[3].displayName) == "HDR"
    && std::string_view(TEXTURE_TYPE_TRAITS[4].displayName) == "UI" && std::string_view(TEXTURE_TYPE_TRAITS[5].displayName) == "Sprite");
static_assert(IsSpriteTexture(TextureType::Sprite) && !IsSpriteTexture(TextureType::UI) && !IsSpriteTexture(TextureType::Color));
static_assert(GetTextureTypeTraits(TextureType::Normal).normalMap && !GetTextureTypeTraits(TextureType::Data).normalMap);
static_assert(GetTextureTypeTraits(TextureType::HDR).hdr && GetTextureTypeTraits(TextureType::HDR).linearData
    && !GetTextureTypeTraits(TextureType::HDR).ldrLinearData);
static_assert(GetTextureTypeTraits(TextureType::Data).ldrLinearData && GetTextureTypeTraits(TextureType::Normal).ldrLinearData
    && !GetTextureTypeTraits(TextureType::Color).linearData);
static_assert(!GetTextureTypeTraits(TextureType::UI).mipStreamable && !GetTextureTypeTraits(TextureType::Sprite).mipStreamable
    && GetTextureTypeTraits(TextureType::Color).mipStreamable);
static_assert(GetTextureTypeTraits(TextureType::HDR).allowedCompressions == TextureCompressionBit(TextureCompression::BC6H));
static_assert(GetTextureTypeTraits(TextureType::Normal).defaultCompression == TextureCompression::BC5
    && GetTextureTypeTraits(TextureType::Normal).defaultNormalizeMipmaps);

/// @brief TextureCompression の名前表。保存名は .tex / .fbx.meta に書く綴り、表示名は UI の見出し。
/// @note 保存名・表示名の唯一の定義。手書きの変換関数を足さず、この表から引く。
inline constexpr util::EnumTable<TextureCompression, 8> TEXTURE_COMPRESSION_TABLE{{{
    {TextureCompression::Auto, "Auto"},
    {TextureCompression::BC1,  "BC1",  "BC1 (RGB)"},
    {TextureCompression::BC3,  "BC3",  "BC3 (RGBA)"},
    {TextureCompression::BC4,  "BC4",  "BC4 (R)"},
    {TextureCompression::BC5,  "BC5",  "BC5 (RG)"},
    {TextureCompression::BC6H, "BC6H", "BC6H (HDR)"},
    {TextureCompression::BC7,  "BC7",  "BC7 (High)"},
    {TextureCompression::None, "None", "None (Uncompressed)"},
}}};

/// @brief TextureFilter の名前表。保存名は .tex に書く綴り (表示名も同じ)。
inline constexpr util::EnumTable<TextureFilter, 4> TEXTURE_FILTER_TABLE{{{
    {TextureFilter::Point,       "Point"},
    {TextureFilter::Bilinear,    "Bilinear"},
    {TextureFilter::Trilinear,   "Trilinear"},
    {TextureFilter::Anisotropic, "Anisotropic"},
}}};

/// @brief TextureWrap の名前表。保存名は .tex に書く綴り (表示名も同じ)。
inline constexpr util::EnumTable<TextureWrap, 4> TEXTURE_WRAP_TABLE{{{
    {TextureWrap::Repeat, "Repeat"},
    {TextureWrap::Clamp,  "Clamp"},
    {TextureWrap::Mirror, "Mirror"},
    {TextureWrap::Border, "Border"},
}}};

/// @brief Texture 内の矩形を名前付きサブアセットとして公開する。
/// @note width/height が 0 の Single Sprite は画像全体を表し、元画像サイズへの依存をメタから排除する。
struct SpriteRect {
    /// @note Sprite 名を変更しても参照を維持する永続 ID。
    /// @note 表示名を参照キーにすると、Sprite Editor でのリネームが Scene / Material の参照切れになる。
    std::string id; ///< Sprite 名を変えても参照が切れない永続 ID。
    std::string name; ///< Inspector に表示する Sprite 名。
    uint32_t x = 0; ///< 矩形の左端 [px]。
    uint32_t y = 0; ///< 矩形の上端 [px]。
    uint32_t width = 0; ///< 矩形の幅 [px]。0 なら画像全体 (Single のとき)。
    uint32_t height = 0; ///< 矩形の高さ [px]。0 なら画像全体 (Single のとき)。
    float pivotX = 0.5f; ///< ピボットの横位置。矩形の幅に対する 0..1。
    float pivotY = 0.5f; ///< ピボットの縦位置。矩形の高さに対する 0..1。
    float borderLeft = 0.0f; ///< 9-slice の左の余白 [px]。
    float borderTop = 0.0f; ///< 9-slice の上の余白 [px]。
    float borderRight = 0.0f; ///< 9-slice の右の余白 [px]。
    float borderBottom = 0.0f; ///< 9-slice の下の余白 [px]。

    bool operator==(const SpriteRect&) const = default;
};

struct TextureImportSettings {
    TextureType        type               = TextureType::Color; ///< テクスチャの用途。
    TextureCompression compression        = TextureCompression::Auto; ///< GPU 圧縮形式。Auto なら用途から選ぶ。
    CompQuality        compressionQuality = CompQuality::Normal; ///< 圧縮の品質。
    bool               srgb              = true; ///< true なら色を sRGB として扱う。
    bool               mipmaps           = true; ///< true ならミップマップを生成する。
    MipFilter          mipFilter         = MipFilter::Kaiser; ///< ミップ生成時の縮小フィルター。
    float              mipSharpen        = 0.0f; ///< ミップの鮮鋭化の強さ。0 で無効。
    float              mipBias           = 0.0f; ///< ミップレベルの選択に加えるバイアス。
    bool               normalizeMipmaps  = false; ///< true ならミップ生成後に法線を正規化し直す。
    bool               flipGreen         = false; ///< true なら法線マップの緑チャンネルを反転する。
    uint32_t           maxSize           = 4096; ///< 読み込み時に収める最大辺 [px]。超える画像は縦横の比を保って縮める。DDS には効かない。
    TextureWrap        wrapU             = TextureWrap::Repeat; ///< U 方向のラップモード。
    TextureWrap        wrapV             = TextureWrap::Repeat; ///< V 方向のラップモード。
    TextureFilter      filter            = TextureFilter::Trilinear; ///< サンプリングのフィルター。
    uint32_t           anisoLevel        = 4; ///< 異方性フィルターの倍率。
    AlphaMode          alphaMode         = AlphaMode::Straight; ///< アルファの扱い。
    bool               alphaDither       = false; ///< true ならアルファにディザをかける。
    SpriteMode         spriteMode        = SpriteMode::Single; ///< Sprite の分割方式。
    float              pixelsPerUnit     = 100.0f; ///< ワールド 1 単位あたりのピクセル数。
    std::vector<SpriteRect> sprites; ///< Multiple のときの Sprite 矩形の一覧。

    bool operator==(const TextureImportSettings&) const = default;
};

/// @brief type からデフォルト設定を返す。.tex ローダーはこれを基にして TOML 値で上書きする。
[[nodiscard]] FBZZ_ENGINE_API TextureImportSettings DefaultSettingsForType(TextureType type);

/// @brief インポート設定から、画素の準備 (最大辺に収める縮小・ミップ生成・ブロック圧縮) に要る値を取り出す。
/// @param[in] settings 確定したインポート設定。
/// @param[in] sourcePath 元画像のパス。大きさとミップを焼き済みの DDS は、縮小も圧縮もしない。
/// @note 圧縮するのは compression に BC7 を明示した画像だけ。ほかの指定と、緑を反転する画像は RGBA8 のまま使う。
[[nodiscard]] FBZZ_ENGINE_API renderer::TextureMipSettings ToTextureMipSettings(
    const TextureImportSettings& settings, const std::string& sourcePath);

/// @brief テクスチャ型のファイルパスから TextureType をヒューリスティックで推定する。
/// @note _n.png → Normal, _d.png → Color 等。
[[nodiscard]] FBZZ_ENGINE_API TextureType GuessTextureType(std::string_view filename);

/// @brief Sprite サブアセット参照は元 Texture パスを壊さない文字列形式で保持する。
/// @note 例: "Assets/UI/Atlas.png::sprite::836d2b4d-…" / "Assets/UI/Atlas.png::sprite::Key_W"
[[nodiscard]] FBZZ_ENGINE_API std::string MakeSpriteReference(
    std::string_view texturePath, std::string_view spriteToken);
[[nodiscard]] FBZZ_ENGINE_API bool ParseSpriteReference(
    std::string_view reference, std::string& outTexturePath, std::string& outSpriteToken);

/// @brief トークンは ID か名前のどちらか。ID を先に見る。
/// @note ID は UUID で人も AI も手で書けない。書ける形が名前しか無いのに ID しか受けないと、名前で
/// @note 書いた参照が «エラーにならずアトラス全面» に化ける。名前はテクスチャ内で一意 (Sprite Editor
/// @note が保証) なので曖昧さは無い。
[[nodiscard]] FBZZ_ENGINE_API const SpriteRect* FindSprite(
    const TextureImportSettings& settings, std::string_view spriteToken);

/// @name 解決結果
/// @note テクスチャ参照 1 件を、描く側が必要とする数値へ解決した結果。
/// @note 「参照を割って .meta を読み、矩形を UV へ直す」処理を UISystem・SpriteRenderer・Inspector が
/// @note それぞれ書いており、幅 0 の Single Sprite が画像全体を指す規則のような細部が写し違いで散って
/// @note いた。解決の正解をここへ 1 箇所に置き、呼ぶ側は結果だけを見る。
/// @{

/// @note 解決が「どこで決まったか」。壊れた参照を無言で全面へ落とさないために持つ。
enum class SpriteResolveStatus {
    NotASpriteReference,      ///< @note "::sprite::" が無い。texturePath がそのまま絵
    TextureSizeUnknown,       ///< @note 元画像がまだ読めていない。次のフレームで解決し直す
    ResolvedById,
    ResolvedByName,
    ResolvedAsImplicitSingle, ///< @note sprites を持たない Single Texture の «全面 1 枚»
    MetaMissing,              ///< @note .meta が読めない
    SpriteNotFound,           ///< @note .meta にそのトークンが無い
};

struct ResolvedSprite {
    std::string   texturePath; ///< 元画像パス (Sprite 参照でなければ入力そのまま)
    std::string   spriteId; ///< Sprite 参照のときだけ非空 (ID か名前)
    math::Vector2 uvMin      = { 0.0f, 0.0f }; ///< 切り抜きの左上の UV。
    math::Vector2 uvMax      = { 1.0f, 1.0f }; ///< 切り抜きの右下の UV。
    math::Vector4 border     = { 0.0f, 0.0f, 0.0f, 0.0f }; ///< 9-slice の余白 L,T,R,B (ピクセル)
    math::Vector2 sizePixels = { 0.0f, 0.0f }; ///< 切り抜きのピクセル寸法 (未解決なら 0)
    math::Vector2 pivot      = { 0.5f, 0.5f }; ///< ピボット。切り抜きの幅と高さに対する 0..1。
    float pixelsPerUnit      = 100.0f; ///< ワールド 1 単位あたりのピクセル数。
    bool  isSpriteReference  = false; ///< 入力が "::sprite::" 形式だった
    bool  resolved           = false; ///< .meta から矩形を取り出せた
    SpriteResolveStatus status = SpriteResolveStatus::NotASpriteReference; ///< 解決の結果。どこで決まったか、失敗したかを示す。
    std::string displayName; ///< 解決できたときの表示名 (Inspector 用)

    /// @note 参照が指す Sprite に辿り着けなかった。呼ぶ側はここで «壊れている» と言ってよい。
    /// @note 読み込み待ち (TextureSizeUnknown) は含めない。待てば直るものを赤くしないため。
    [[nodiscard]] bool IsBroken() const
    {
        return status == SpriteResolveStatus::MetaMissing
            || status == SpriteResolveStatus::SpriteNotFound;
    }
};
/// @}

/// @param[in] textureWidth  元画像の実ピクセル幅。0 以下だと UV へ直せないため矩形は解決しない。
/// @param[in] textureHeight 同・高さ。
[[nodiscard]] FBZZ_ENGINE_API ResolvedSprite ResolveSpriteReference(
    std::string_view reference, float textureWidth, float textureHeight);

/// @note Sprite トークン (ID または名前) から .meta 上の ID を引く。見つからなければ空。
/// @note 名前で書かれた参照を保存形 (ID) へ正規化するのに使う。
[[nodiscard]] FBZZ_ENGINE_API std::string LookupSpriteId(
    std::string_view texturePath, std::string_view spriteToken);

/// @note 同・表示名。ヒント併記と Inspector の表示に使う。
[[nodiscard]] FBZZ_ENGINE_API std::string LookupSpriteName(
    std::string_view texturePath, std::string_view spriteToken);

/// @note .meta のインポート設定を、書き込み時刻で無効化しながら共有キャッシュから読む。
/// @note Sprite の解決は毎フレーム・毎ドローで走る。素直に読むと 1 件につき数千行の TOML を毎回
/// @note パースすることになる。
/// @param[in] texturePathOrRef 元画像パス。Sprite 参照を渡してもよい (接尾辞は落とす)。
[[nodiscard]] FBZZ_ENGINE_API bool GetCachedTextureImportSettings(
    std::string_view texturePathOrRef, TextureImportSettings& outSettings);

/// @brief テクスチャの色が sRGB で符号化されているか。シェーダーが線形へ直すかどうかを決めるのに使う。
/// @param[in] texturePathOrRef 元画像パス。GUID 参照や Sprite 参照も渡せる。
/// @return .meta のインポート設定の srgb。.meta に設定が無ければ、ファイル名から推定した種類の既定値。空のパスは false。
/// @note GetCachedTextureImportSettings と同じ共有キャッシュを読み、設定の複製は作らない。
/// @note 粒子と軌跡が毎フレーム尋ねるので、同じ参照の答えは 0.25 秒まで使い回す。InvalidateTextureImportSettings の後は、すぐに読み直す。
[[nodiscard]] FBZZ_ENGINE_API bool IsTextureSrgb(std::string_view texturePathOrRef);

/// @note .meta を書き換えた側が呼ぶ。次の解決で読み直させる。
/// @note 書き込み時刻でも気付けるが、同一秒内の連続 Apply を取りこぼさないために明示で潰す。
FBZZ_ENGINE_API void InvalidateTextureImportSettings(std::string_view texturePathOrRef);

struct TextureAsset {
    std::string                                    sourcePath; ///< .tex なら source フィールドが指す画像パス、直参照なら自身のパス
    TextureImportSettings                          settings; ///< インポート設定。
    renderer::ResourceHandle<renderer::TextureTag> gpuHandle; ///< ロード後に設定
    /// @note 元画像の寸法。最大辺や品質段で縮小して常駐していても元の値。0 は未知 (GPU 実体の寸法を使う)。
    /// @note スプライト矩形はピクセル単位で書かれているので、UV への換算は必ずこの寸法で行う。
    uint32_t                                       sourceWidth  = 0; ///< 元画像の幅 [px]。
    uint32_t                                       sourceHeight = 0; ///< 元画像の高さ [px]。
};

} // namespace fbzz::asset
