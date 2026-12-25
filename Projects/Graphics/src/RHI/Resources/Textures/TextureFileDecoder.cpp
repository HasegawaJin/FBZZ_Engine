/// @file    TextureFileDecoder.cpp
/// @brief   DirectXTex で読んだ画像を RGBA8 ミップ列へ展開する。
/// @author  Hasegawa Jin
/// @date    2026-09-19
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#include "../../Platform/ScopedComApartment.hpp"

#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Core/Util/StringUtils.hpp>

#include <DirectXTex.h>

#include <algorithm>
#include <cassert>
#include <cstring>
#include <limits>

/// @note DirectXTex/WIC が内部で CoCreateInstance を呼ぶため ole32.lib をリンクする。
#pragma comment(lib, "ole32.lib")

namespace fbzz::renderer {

namespace {

/// @brief 文字列 text が、大文字小文字を区別せず suffix で終わるかを返す。拡張子 (".PNG" と ".png" など) の判定に使う。
bool EndsWithCI(const std::string& text, const char* suffix)
{
    const std::size_t length = std::strlen(suffix);
    if (text.size() < length) {
        return false;
    }
    return _stricmp(text.c_str() + text.size() - length, suffix) == 0;
}

/// @brief エラー文字列を "メッセージ: ファイルパス" の形で作って outError に入れる。
/// @note outError が null なら何もしない (呼び出し側が理由を要らないとき)。
void SetError(std::string* outError, const char* message, const std::string& path)
{
    if (outError) {
        *outError = std::string(message) + ": " + path;
    }
}

/// @brief DirectXTex が持つ RGBA8 の画像を、隙間なく詰めた 1 段として取り出す。
/// @note 元データは行の末尾に余白 (rowPitch) を持つことがあるため、行ごとにコピーする。
DecodedTextureMips::Mip CopyToMip(const DirectX::Image& source)
{
    DecodedTextureMips::Mip mip;
    mip.width = static_cast<std::uint32_t>(source.width);
    mip.height = static_cast<std::uint32_t>(source.height);
    const std::size_t rowBytes = source.width * 4u;
    mip.pixels.resize(rowBytes * source.height);
    for (std::size_t row = 0; row < source.height; ++row) {
        std::memcpy(mip.pixels.data() + row * rowBytes, source.pixels + row * source.rowPitch, rowBytes);
    }
    return mip;
}

/// @brief 画像を extent の大きさへ縮める。
/// @param[in] colorSpace 色空間と処理系の指定。縮小のフィルターはこの関数が選ぶ。
/// @return 縮められなければ false。
bool ShrinkImage(const DirectX::Image& source, TextureExtent extent, DirectX::TEX_FILTER_FLAGS colorSpace, DirectX::ScratchImage& out)
{
    // ちょうど半分ならミップと同じ Box、ほかの倍率では Triangle を使う。Triangle は元の画素をすべて面積に応じて混ぜる。
    // DirectXTex の既定の Linear は近くの 4 画素しか見ないため、半分より小さくすると読み飛ばす画素ができ、細かい模様が崩れる。
    const bool half = source.width == extent.width * 2u && source.height == extent.height * 2u;
    const auto filter = colorSpace | (half ? DirectX::TEX_FILTER_BOX : DirectX::TEX_FILTER_TRIANGLE);
    return SUCCEEDED(DirectX::Resize(source, extent.width, extent.height, filter, out));
}

} // namespace

TextureExtent FitTextureExtent(TextureExtent source, std::uint32_t maxSize)
{
    const std::uint32_t longest = (std::max)(source.width, source.height);
    if (maxSize == 0 || longest <= maxSize) {
        return source;
    }

    // 長い辺を maxSize にする倍率を、両方の辺にかける。掛け算があふれないよう 64 ビットで計算する。
    // GPU は BC7 の画像に 4 の倍数の幅と高さを求めるので、縮めるついでにそろえておく。
    const auto fit = [&](std::uint32_t side) {
        const auto scaled = static_cast<std::uint32_t>(static_cast<std::uint64_t>(side) * maxSize / longest);
        return scaled < TEXTURE_BLOCK_SIZE ? (std::max)(scaled, 1u) : scaled - scaled % TEXTURE_BLOCK_SIZE;
    };
    return { fit(source.width), fit(source.height) };
}

/// @brief 拡張子から、CPU でミップを自動生成できる形式 (PNG / JPEG) かを返す。
/// @note DDS などは、ファイル自身がミップを持つので対象外。
bool SupportsAutomaticTextureMips(const std::string& path)
{
    return EndsWithCI(path, ".png") || EndsWithCI(path, ".jpg") || EndsWithCI(path, ".jpeg");
}

/// @brief 1 段しかない画像を設定の最大辺に収め、ミップ (縮小画像を 1/2 ずつ最後の 1x1 まで並べたもの。遠くの絵のちらつきを抑える) を CPU で作って追加する。
/// @return 失敗したら理由を outError に入れて false。既にミップがある画像と、縮小もミップも要らない画像は、何もせず true。
bool PrepareTextureMipmaps(const std::string& path, DecodedTextureMips& texture,
                          const TextureMipSettings& settings, std::string* outError)
{
    const bool makesMips = settings.enabled && SupportsAutomaticTextureMips(path);
    if (!makesMips && settings.maxSize == 0) {
        return true;
    }
    if (texture.mips.empty()) {
        SetError(outError, "No source image for mip generation", path);
        return false;
    }
    if (texture.mips.size() > 1) {
        return true;
    }
    // 0 段目の画素数が、幅 x 高さ x 4 バイト (RGBA 各 8 ビット) と一致するか確かめる。掛け算のあふれも検査し、壊れたデータで範囲外を読まないようにする。
    auto& base = texture.mips[0];
    const std::size_t rowBytes = static_cast<std::size_t>(base.width) * 4u;
    if (base.width == 0 || base.height == 0 || rowBytes / 4u != base.width
        || rowBytes > (std::numeric_limits<std::size_t>::max)() / base.height
        || base.pixels.size() != rowBytes * base.height) {
        SetError(outError, "Invalid pixel count in the mip generation source", path);
        return false;
    }
    const TextureExtent original{ base.width, base.height };
    const TextureExtent extent = FitTextureExtent(original, settings.maxSize);
    const bool shrinks = extent != original;
    const bool needsMips = makesMips && (extent.width > 1 || extent.height > 1);
    if (!shrinks && !needsMips) {
        return true;
    }

    // DirectXTex (画像処理ライブラリ) が読める形に、0 段目の画素データを包む。
    DirectX::Image image{};
    image.width = base.width;
    image.height = base.height;
    image.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image.rowPitch = rowBytes;
    image.slicePitch = base.pixels.size();
    image.pixels = base.pixels.data();
    // 非 WIC の既定フィルターは 2 冪寸法に Box、それ以外に Linear を使い、sRGB とアルファを独立に扱う。
    /// @see https://github.com/microsoft/DirectXTex/wiki/Filter-Flags Color space / WIC usage / Algorithm
    // 縮小の方法を選ぶ。WIC 版を使わず DirectXTex 自身の処理に固定して、環境による結果の違いを避ける。
    // sRGB の画像なら、色を線形な明るさに直して平均してから戻す (そうしないと縮小した絵が暗くなる)。
    const auto filter = static_cast<DirectX::TEX_FILTER_FLAGS>(DirectX::TEX_FILTER_FORCE_NON_WIC
        | (settings.srgb ? DirectX::TEX_FILTER_SRGB : DirectX::TEX_FILTER_DEFAULT));

    // 最大辺を超える画像は先に縮め、ミップも品質段も縮めた画像から作る。
    DirectX::ScratchImage shrunk;
    if (shrinks) {
        if (!ShrinkImage(image, extent, filter, shrunk)) {
            SetError(outError, "Cannot shrink the image to the max size", path);
            return false;
        }
        image = *shrunk.GetImage(0, 0, 0);
    }
    std::vector<DecodedTextureMips::Mip> levels;
    levels.push_back(shrinks ? CopyToMip(image) : base);

    // ミップの連なりを生成し、1 段目以降を 1 段ずつ取り出して詰め直す。
    if (needsMips) {
        DirectX::ScratchImage chain;
        if (FAILED(DirectX::GenerateMipMaps(image, filter, 0, chain))) {
            SetError(outError, "Mip generation failed", path);
            return false;
        }
        for (std::size_t level = 1; level < chain.GetMetadata().mipLevels; ++level) {
            const DirectX::Image* source = chain.GetImage(level, 0, 0);
            if (!source) {
                SetError(outError, "Cannot retrieve the generated mip", path);
                return false;
            }
            levels.push_back(CopyToMip(*source));
        }
    }
    texture.mips = std::move(levels);
    return true;
}

/// @brief 全ミップの画素データの合計バイト数を返す。メモリ使用量の見積もりに使う。
std::size_t DecodedTextureMips::ByteSize() const
{
    std::size_t bytes = 0;
    for (const Mip& mip : mips) {
        bytes += mip.pixels.size();
    }
    return bytes;
}

/// @brief DDS ファイルが、CPU で RGBA8 に展開できない形式 (キューブマップ・配列・3D・HDR・BC6H 圧縮) かを返す。
/// @note そのようなファイルは、GPU 側が直接読み込む経路を使う必要がある。拡張子が DDS 以外や読めない場合は false。
bool RequiresNativeTextureUpload(const std::string& path)
{
    if (!EndsWithCI(path, ".dds")) {
        return false;
    }
    DirectX::TexMetadata metadata{};
    if (FAILED(DirectX::GetMetadataFromDDSFile(util::StringUtils::ToWide(path).c_str(),
               DirectX::DDS_FLAGS_NONE, metadata))) {
        return false;
    }
    return metadata.IsCubemap() || metadata.arraySize != 1 || metadata.dimension != DirectX::TEX_DIMENSION_TEXTURE2D
        || metadata.format == DXGI_FORMAT_R16G16B16A16_FLOAT || metadata.format == DXGI_FORMAT_R32G32B32A32_FLOAT
        || metadata.format == DXGI_FORMAT_BC6H_UF16 || metadata.format == DXGI_FORMAT_BC6H_SF16;
}

/// @brief 展開したミップを、GPU へ送る用の (先頭ポインター・幅・高さ・形式) の並びに変換する。
/// @return 空や 0 サイズのミップがあれば false。
bool DecodedTextureMips::ToMipData(std::vector<TextureMipData>& out) const
{
    out.clear();
    if (mips.empty()) {
        return false;
    }
    out.reserve(mips.size());
    for (const Mip& mip : mips) {
        if (mip.width == 0 || mip.height == 0 || mip.pixels.empty()) {
            return false;
        }
        out.push_back({ mip.pixels.data(), mip.width, mip.height, format });
    }
    return true;
}

/// @brief 画像ファイル (DDS / TGA / PNG・JPEG など) を読み込み、全ミップを RGBA8 (1 画素 4 バイト) に展開して out に入れる。
/// @return 失敗したら理由を outError に入れて false。
/// @note dropTopLevels は画質を落とすために捨てる上位段の数 (大きい段から捨てる)。
bool DecodeTextureFileRGBA8(const std::string& path, DecodedTextureMips& out, std::string* outError,
                            std::uint32_t dropTopLevels)
{
    out.mips.clear();
    out.format = TexturePixelFormat::RGBA8;
    out.sourceWidth = 0;
    out.sourceHeight = 0;
    // WIC (Windows の画像読み込み部品) は COM という仕組みの上で動くので、読み込みの間だけこのスレッドで COM を使える状態にする。
    const detail::ScopedComApartment apartment;

    DirectX::ScratchImage source;
    const std::wstring widePath = util::StringUtils::ToWide(path);
    HRESULT result = E_FAIL;
    // 拡張子で読み込み方を切り替える。DDS と TGA は専用の読み込み、それ以外は WIC に任せる。
    if (EndsWithCI(path, ".dds")) {
        result = DirectX::LoadFromDDSFile(widePath.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, source);
    }
    else if (EndsWithCI(path, ".tga")) {
        result = DirectX::LoadFromTGAFile(widePath.c_str(), nullptr, source);
    }
    else {
        result = DirectX::LoadFromWICFile(widePath.c_str(), DirectX::WIC_FLAGS_NONE, nullptr, source);
    }
    if (FAILED(result) || source.GetImageCount() == 0) {
        SetError(outError, "Cannot load the image", path);
        return false;
    }

    // ファイルに «sRGB の画像» という印があると、DirectXTex は名前に _SRGB の付く形式で返す。そのまま下の Convert や Decompress へ渡すと、
    // 印の無い形式へ移すときに色を線形の明るさへ直すので、画素の値が小さくなる (128 は 55 になる)。
    // このエンジンは画素を保存された値のまま GPU へ送り、線形へ直すのはシェーダーの SRGBToLinear に任せている。
    // ここでも直すと変換が 2 回かかって暗くなるので、画素には触れずに形式の名前だけを印の無いものへ付け替える。
    // sRGB の画像かどうかは .meta の srgb で決まり、ファイルの印の有無で見え方が変わることはない。
    const DXGI_FORMAT storedFormat = DirectX::MakeLinear(source.GetMetadata().format);
    if (storedFormat != source.GetMetadata().format && !source.OverrideFormat(storedFormat)) {
        SetError(outError, "Cannot read the color format", path);
        return false;
    }

    // 元画像の大きさを記録する (上位段を捨てても、元の寸法を後で参照できるように)。
    out.sourceWidth  = static_cast<std::uint32_t>(source.GetMetadata().width);
    out.sourceHeight = static_cast<std::uint32_t>(source.GetMetadata().height);

    // DDS に入っているミップは全段展開する。フリップブックの «コマを跨がないミップ» は
    // 焼く側でしか作れないので、ここで 0 段目だけにすると遠くの粒子がちらつく。
    const std::size_t mipCount = (std::max)(source.GetMetadata().mipLevels, std::size_t{ 1 });
    // 品質段: ミップを持つ画像は上位の段を捨てるだけで済む。1 段だけの画像は展開後に縮小する。
    // どの段から使うかを決める。最小の段 (1 つは残す) を超えて捨てないよう制限する。
    const std::size_t firstLevel = mipCount > 1
        ? (std::min)(static_cast<std::size_t>(dropTopLevels), mipCount - 1) : 0;

    out.mips.reserve(mipCount - firstLevel);
    // 段ごとに RGBA8 へ変換して詰める。
    for (std::size_t level = firstLevel; level < mipCount; ++level) {
        const DirectX::Image* image = source.GetImage(level, 0, 0);
        if (image == nullptr) {
            break;
        }

        DirectX::ScratchImage converted;
        // すでに RGBA8 でなければ変換する。圧縮形式 (BC など) は展開 (Decompress)、それ以外は形式変換 (Convert)。
        if (image->format != DXGI_FORMAT_R8G8B8A8_UNORM) {
            result = DirectX::IsCompressed(image->format)
                ? DirectX::Decompress(*image, DXGI_FORMAT_R8G8B8A8_UNORM, converted)
                : DirectX::Convert(*image, DXGI_FORMAT_R8G8B8A8_UNORM,
                                   DirectX::TEX_FILTER_DEFAULT, 0.0f, converted);
            if (FAILED(result)) {
                SetError(outError, "RGBA8 conversion failed", path);
                out.mips.clear();
                return false;
            }
            image = converted.GetImage(0, 0, 0);
        }

        out.mips.push_back(CopyToMip(*image));
    }
    if (out.mips.empty()) {
        SetError(outError, "The image has no level 0", path);
        return false;
    }
    // ミップを持たない画像は、ここで 1/2 の縮小を必要な回数だけ繰り返して品質段を反映する。
    if (mipCount == 1) {
        for (std::uint32_t i = 0; i < dropTopLevels && (out.mips[0].width > 1 || out.mips[0].height > 1); ++i) {
            out.mips[0] = DownsampleRGBA8Box2x(out.mips[0]);
        }
    }
    return true;
}

/// @brief 法線マップの緑チャンネル (Y 方向) を反転する。
/// @note OpenGL 形式と DirectX 形式で上下の向きが逆なため、取り込み時に合わせる。
void FlipTextureGreen(DecodedTextureMips& texture)
{
    // 圧縮済みの画素は成分ごとに書き換えられない。Asset 層は緑を反転する画像を圧縮の対象から外す。
    assert(texture.format == TexturePixelFormat::RGBA8);
    for (DecodedTextureMips::Mip& mip : texture.mips) {
        for (std::size_t pixel = 1; pixel < mip.pixels.size(); pixel += 4) {
            mip.pixels[pixel] = static_cast<std::uint8_t>(255u - mip.pixels[pixel]);
        }
    }
}

/// @brief 画像を縦横それぞれ半分にする (ボックスフィルター: 2x2 の 4 画素を平均する方法)。
DecodedTextureMips::Mip DownsampleRGBA8Box2x(const DecodedTextureMips::Mip& source)
{
    DecodedTextureMips::Mip result;
    result.width  = (std::max)(source.width / 2u, 1u);
    result.height = (std::max)(source.height / 2u, 1u);
    result.pixels.resize(static_cast<std::size_t>(result.width) * result.height * 4u);
    const auto texel = [&](std::uint32_t x, std::uint32_t y, std::uint32_t channel) -> std::uint32_t {
        x = (std::min)(x, source.width - 1u);
        y = (std::min)(y, source.height - 1u);
        return source.pixels[(static_cast<std::size_t>(y) * source.width + x) * 4u + channel];
    };
    for (std::uint32_t y = 0; y < result.height; ++y) {
        for (std::uint32_t x = 0; x < result.width; ++x) {
            for (std::uint32_t c = 0; c < 4; ++c) {
                // 2x2 の平均を四捨五入する。奇数幅の端は最後の列を重ねて使う。
                const std::uint32_t sum = texel(x * 2, y * 2, c) + texel(x * 2 + 1, y * 2, c)
                                        + texel(x * 2, y * 2 + 1, c) + texel(x * 2 + 1, y * 2 + 1, c);
                result.pixels[(static_cast<std::size_t>(y) * result.width + x) * 4u + c] =
                    static_cast<std::uint8_t>((sum + 2u) / 4u);
            }
        }
    }
    return result;
}

} // namespace fbzz::renderer
