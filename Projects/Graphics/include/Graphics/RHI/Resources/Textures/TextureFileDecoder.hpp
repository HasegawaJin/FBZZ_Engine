/// @file    TextureFileDecoder.hpp
/// @brief   画像ファイルを GPU 非依存のミップ列へ展開し、必要ならブロック圧縮する。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <cstddef>
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace fbzz::renderer {
/// @note Asset 層が .meta と型の既定値から決め、ワーカーへは Snapshot 時点の値を渡す。
struct TextureMipSettings {
    bool enabled = true;  ///< 自動ミップ生成を行うか。
    bool srgb = true;  ///< sRGB として読むか。
    TexturePixelFormat format = TexturePixelFormat::RGBA8;  ///< ストリーミングとキャッシュが持つ画素形式。その場で読む同期経路は変換を待たず RGBA8 を使う。
    std::uint8_t compressionTolerance = 24;  ///< BC7 の速い変換で許す成分の差 (0..255)。超えたブロックだけ時間をかけて変換し直す。
    std::uint32_t maxSize = 0;  ///< 0 段目の長い辺の上限 [px]。超える画像は縮めてから使う。0 なら縮めない。
};

/// @brief 画像の幅と高さ [px]。
struct TextureExtent {
    std::uint32_t width = 0;  ///< 幅 [px]。
    std::uint32_t height = 0;  ///< 高さ [px]。

    bool operator==(const TextureExtent&) const = default;
};

/// @brief 縦横の比を保ち、長い辺を maxSize に収めた大きさを返す。
/// @param[in] source 元画像の大きさ。
/// @param[in] maxSize 長い辺の上限 [px]。0 なら縮めない。
/// @return 収まっている画像は元の大きさ。縮めたときは、BC7 に圧縮できるよう 4 以上の辺を 4 の倍数へ切り捨てる。
[[nodiscard]] FBZZ_GRAPHICS_API TextureExtent FitTextureExtent(TextureExtent source, std::uint32_t maxSize);

/// @return 自動ミップ生成を行う PNG / JPG / JPEG なら true。DDS の既存ミップは変更しない。
[[nodiscard]] FBZZ_GRAPHICS_API bool SupportsAutomaticTextureMips(const std::string& path);

/// @brief RGBA8 の 2D 経路で表現できない DDS (キューブ・配列・浮動小数点) かをヘッダーから判定する。
[[nodiscard]] FBZZ_GRAPHICS_API bool RequiresNativeTextureUpload(const std::string& path);

/// @brief 展開済みテクスチャ。各段は隙間なく詰めた画素で、形式は全段で同じ。
/// @note ワーカースレッドの成果物として渡すため、GPU ハンドルも DX 型も持たない。
/// @see Docs/design/asset-streaming.md «CPU 読み込み・依存関係»
struct DecodedTextureMips {
    struct Mip {
        std::uint32_t              width  = 0;  ///< この mip の幅 [px]。
        std::uint32_t              height = 0;  ///< この mip の高さ [px]。
        std::vector<std::uint8_t>  pixels;  ///< TextureMipBytes(format, width, height) バイトの画素列。
    };
    std::vector<Mip> mips;  ///< 展開済みの mip 列。0 番が最大。
    /// @note 元画像の 0 段目の寸法。上位 mip を落として展開しても元の値を持つ (スプライト矩形の換算に使う)。
    std::uint32_t    sourceWidth  = 0;
    std::uint32_t    sourceHeight = 0;  ///< 元画像の 0 段目の高さ [px]。
    TexturePixelFormat format = TexturePixelFormat::RGBA8;  ///< 全段の画素形式。ファイルからの展開直後は RGBA8。

    /// @brief 全 mip のピクセルの合計バイト数を返す。
    [[nodiscard]] FBZZ_GRAPHICS_API std::size_t ByteSize() const;

    /// @brief 転送 API へ渡すビューを作る。
    /// @return 段が無い、または寸法 0 の段があれば false。
    /// @warning out の各要素は this の画素を指す。this より長く保持しない。
    [[nodiscard]] FBZZ_GRAPHICS_API bool ToMipData(std::vector<TextureMipData>& out) const;
};

/// @brief 0 段目を設定の最大辺に収め、対応する画像では 1x1 までのミップを生成する。元画像寸法は変えない。
/// @return 縮小か生成に失敗したら false (理由は outError、null 可)。失敗時は texture を変更しない。
/// @note 最大辺に収まる画像は、0 段目の画素を変えない。既存ミップ列は縮小も生成もせず、そのまま使う。
/// @note ミップの生成は、OFF・対応外の形式・1x1 では行わない。sRGB はリニア空間で縮小する。
/// @note スレッドセーフ。CPU 展開後、品質段の選択およびキャッシュ保存より前に呼ぶ。
/// @see https://github.com/microsoft/DirectXTex/wiki/GenerateMipMaps levels=0 は 1x1 までの全段を生成する。
[[nodiscard]] FBZZ_GRAPHICS_API bool PrepareTextureMipmaps(const std::string& path, DecodedTextureMips& texture,
    const TextureMipSettings& settings, std::string* outError = nullptr);

/// @brief 2x2 の平均で半分に縮める (RGBA8、各段 1 以上)。ミップを持たない画像の品質段縮小に使う。
[[nodiscard]] FBZZ_GRAPHICS_API DecodedTextureMips::Mip DownsampleRGBA8Box2x(const DecodedTextureMips::Mip& source);

/// @brief DDS / TGA / WIC 形式の画像を RGBA8 へ展開する。DDS のミップは全段、他は 0 段目のみ。
/// @param[in] dropTopLevels 上位から落とす段数。ミップ付きは段を捨て、1 段の画像は DownsampleRGBA8Box2x を n 回かける。
/// @return 読めない・変換できなければ false (理由は outError、null 可)。out の中身は未定義。
/// @note スレッドセーフ。COM 未初期化のスレッドでは呼び出しの間だけ MTA で初期化する (WIC のため)。
/// @note 画素はファイルに保存された値のまま返す。PNG の sRGB・ガンマの印や DDS の _SRGB 形式による色の変換はしない (線形へ直すのはシェーダー)。
/// @note 元画像は索引を持たないので全体を読む。部分 I/O は TextureStreamCache (.fztc) が受け持つ。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/combaseapi/nf-combaseapi-coinitializeex CoInitializeEx
[[nodiscard]] FBZZ_GRAPHICS_API bool DecodeTextureFileRGBA8(const std::string& path, DecodedTextureMips& out,
                                          std::string* outError = nullptr,
                                          std::uint32_t dropTopLevels = 0);

/// @brief 全ミップを BC7 へ変換し、メモリを RGBA8 の 1/4 にする。
/// @param[in,out] texture 変換する画像。失敗・中断時は変更しない。
/// @param[in] tolerance 速い変換で許す成分の差 (0..255)。小さいほど元の色に近く、時間がかかる。
/// @param[in] threadCount 呼び出したスレッドを含めて、変換に使うスレッドの数。0 は 1 と同じ。結果は数によらず同じ。
/// @param[in] stop 停止要求。受けると途中で false を返す。
/// @param[out] outError 失敗・中断の理由 (null 可)。
/// @return 変換に失敗、または中断したら false。
/// @note 0 段目の幅か高さが 4 の倍数でない画像、ミップを持たない画像、変換済みの画像は変更せず true を返す。
/// @note スレッドセーフ。2048x2048 を 1 スレッドで変換すると数十秒かかるので、待てるスレッドから呼び、結果をキャッシュに残す。
/// @note 加わるスレッドは、呼び出したスレッドと同じ優先度で動き、戻る前にすべて終わる。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/bc7-format BC7 format
[[nodiscard]] FBZZ_GRAPHICS_API bool CompressTextureMips(DecodedTextureMips& texture, int tolerance,
                                       std::uint32_t threadCount = 1, std::stop_token stop = {},
                                       std::string* outError = nullptr);

/// @brief 全ミップの緑成分を反転する。元画像とキャッシュは変更しない。
/// @pre texture は RGBA8。
FBZZ_GRAPHICS_API void FlipTextureGreen(DecodedTextureMips& texture);

} // namespace fbzz::renderer
