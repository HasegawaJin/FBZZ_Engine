/// @file    TextureFileDecoder.hpp
/// @brief   画像ファイルを GPU 非依存の RGBA8 ミップ列へ展開する。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fbzz::renderer {
/// @note Asset 層が .meta と型の既定値から決め、ワーカーへは Snapshot 時点の値を渡す。
struct TextureMipSettings {
    bool enabled = true;  ///< 自動ミップ生成を行うか。
    bool srgb = true;  ///< sRGB として読むか。
};

/// @return 自動ミップ生成を行う PNG / JPG / JPEG なら true。DDS の既存ミップは変更しない。
[[nodiscard]] FBZZ_GRAPHICS_API bool SupportsAutomaticTextureMips(const std::string& path);

/// @brief RGBA8 の 2D 経路で表現できない DDS (キューブ・配列・浮動小数点) かをヘッダーから判定する。
[[nodiscard]] FBZZ_GRAPHICS_API bool RequiresNativeTextureUpload(const std::string& path);

/// @brief 展開済みテクスチャ。各段は行ピッチ width*4 の詰めた RGBA8。
/// @note ワーカースレッドの成果物として渡すため、GPU ハンドルも DX 型も持たない。
/// @see Docs/design/asset-streaming.md «CPU 読み込み・依存関係»
struct DecodedTextureRGBA8 {
    struct Mip {
        std::uint32_t              width  = 0;  ///< この mip の幅 [px]。
        std::uint32_t              height = 0;  ///< この mip の高さ [px]。
        std::vector<std::uint8_t>  rgba;  ///< RGBA8 の詰めたピクセル列。
    };
    std::vector<Mip> mips;  ///< 展開済みの mip 列。0 番が最大。
    /// @note 元画像の 0 段目の寸法。上位 mip を落として展開しても元の値を持つ (スプライト矩形の換算に使う)。
    std::uint32_t    sourceWidth  = 0;
    std::uint32_t    sourceHeight = 0;  ///< 元画像の 0 段目の高さ [px]。

    /// @brief 全 mip のピクセルの合計バイト数を返す。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t ByteSize() const;

    /// @brief 転送 API へ渡すビューを作る。
    /// @return 段が無い、または寸法 0 の段があれば false。
    /// @warning out の各要素は this の画素を指す。this より長く保持しない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool ToMipData(std::vector<TextureMipData>& out) const;
};

/// @brief 対応する画像の 0 段目から 1x1 までミップを生成し、元画像寸法と 0 段目の画素を保つ。
/// @return 生成できなければ false (理由は outError、null 可)。失敗時は texture を変更しない。
/// @note OFF・対応外の形式・既存ミップ列・1x1 は変更しない。sRGB はリニア空間で縮小する。
/// @note スレッドセーフ。CPU 展開後、品質段の選択およびキャッシュ保存より前に呼ぶ。
/// @see https://github.com/microsoft/DirectXTex/wiki/GenerateMipMaps levels=0 は 1x1 までの全段を生成する。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareTextureMipmaps(const std::string& path, DecodedTextureRGBA8& texture,
    const TextureMipSettings& settings, std::string* outError = nullptr);

/// @brief 2x2 の平均で半分に縮める (RGBA8、各段 1 以上)。ミップを持たない画像の品質段縮小に使う。
[[nodiscard]] FBZZ_GRAPHICS_API DecodedTextureRGBA8::Mip DownsampleRGBA8Box2x(const DecodedTextureRGBA8::Mip& source);

/// @brief DDS / TGA / WIC 形式の画像を RGBA8 へ展開する。DDS のミップは全段、他は 0 段目のみ。
/// @param[in] dropTopLevels 上位から落とす段数。ミップ付きは段を捨て、1 段の画像は DownsampleRGBA8Box2x を n 回かける。
/// @return 読めない・変換できなければ false (理由は outError、null 可)。out の中身は未定義。
/// @note スレッドセーフ。COM 未初期化のスレッドでは呼び出しの間だけ MTA で初期化する (WIC のため)。
/// @note 元画像は索引を持たないので全体を読む。部分 I/O は TextureStreamCache (.fztc) が受け持つ。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex CoInitializeEx
[[nodiscard]] FBZZ_GRAPHICS_API bool DecodeTextureFileRGBA8(const std::string& path, DecodedTextureRGBA8& out,
                                          std::string* outError = nullptr,
                                          std::uint32_t dropTopLevels = 0);

/// @brief 全ミップの緑成分を反転する。元画像とキャッシュは変更しない。
FBZZ_GRAPHICS_API void FlipTextureGreen(DecodedTextureRGBA8& texture);

} // namespace fbzz::renderer
