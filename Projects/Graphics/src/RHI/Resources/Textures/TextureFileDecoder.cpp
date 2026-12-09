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
#include <cstring>
#include <limits>

/// @note DirectXTex/WIC が内部で CoCreateInstance を呼ぶため ole32.lib をリンクする。
#pragma comment(lib, "ole32.lib")

namespace fbzz::renderer {

namespace {

// 文字列 text が、大文字小文字を区別せず suffix で終わるかを返す。拡張子 (".PNG" と ".png" など) の判定に使う。
bool EndsWithCI(const std::string& text, const char* suffix)
{
    const std::size_t length = std::strlen(suffix);
    if (text.size() < length) {
        return false;
    }
    return _stricmp(text.c_str() + text.size() - length, suffix) == 0;
}

// エラー文字列を "メッセージ: ファイルパス" の形で作って outError に入れる。outError が null なら何もしない (呼び出し側が理由を要らないとき)。
void SetError(std::string* outError, const char* message, const std::string& path)
{
    if (outError) {
        *outError = std::string(message) + ": " + path;
    }
}

} // namespace

// 拡張子から、CPU でミップを自動生成できる形式 (PNG / JPEG) かを返す。DDS などは、ファイル自身がミップを持つので対象外。
bool SupportsAutomaticTextureMips(const std::string& path)
{
    return EndsWithCI(path, ".png") || EndsWithCI(path, ".jpg") || EndsWithCI(path, ".jpeg");
}

// 1 段しかない画像に、ミップ (縮小画像を 1/2 ずつ最後の 1x1 まで並べたもの。遠くの絵のちらつきを抑える) を CPU で作って追加する。
// 既にミップがある・機能が無効・対象外の形式なら何もせず true を返す。失敗したら理由を outError に入れて false。
bool PrepareTextureMipmaps(const std::string& path, DecodedTextureRGBA8& texture,
                          const TextureMipSettings& settings, std::string* outError)
{
    if (!settings.enabled || !SupportsAutomaticTextureMips(path)) {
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
        || base.rgba.size() != rowBytes * base.height) {
        SetError(outError, "Invalid pixel count in the mip generation source", path);
        return false;
    }
    if (base.width == 1 && base.height == 1) {
        return true;
    }

    // DirectXTex (画像処理ライブラリ) が読める形に、0 段目の画素データを包む。
    DirectX::Image image{};
    image.width = base.width;
    image.height = base.height;
    image.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    image.rowPitch = rowBytes;
    image.slicePitch = base.rgba.size();
    image.pixels = base.rgba.data();
    // 非 WIC の既定フィルターは 2 冪寸法に Box、それ以外に Linear を使い、sRGB とアルファを独立に扱う。
    /// @see https://github.com/microsoft/DirectXTex/wiki/Filter-Flags Color space / WIC usage / Algorithm
    // 縮小の方法を選ぶ。WIC 版を使わず DirectXTex 自身の処理に固定して、環境による結果の違いを避ける。
    // sRGB の画像なら、色を線形な明るさに直して平均してから戻す (そうしないと縮小した絵が暗くなる)。
    const auto filter = static_cast<DirectX::TEX_FILTER_FLAGS>(DirectX::TEX_FILTER_FORCE_NON_WIC
        | (settings.srgb ? DirectX::TEX_FILTER_SRGB : DirectX::TEX_FILTER_DEFAULT));
    // ミップの連なりを生成する。
    DirectX::ScratchImage chain;
    if (FAILED(DirectX::GenerateMipMaps(image, filter, 0, chain))) {
        SetError(outError, "Mip generation failed", path);
        return false;
    }

    // 0 段目は元のまま、1 段目以降を生成結果から 1 段ずつ取り出して詰め直す。
    std::vector<DecodedTextureRGBA8::Mip> levels;
    levels.reserve(chain.GetMetadata().mipLevels);
    levels.push_back(base);
    for (std::size_t level = 1; level < chain.GetMetadata().mipLevels; ++level) {
        const DirectX::Image* source = chain.GetImage(level, 0, 0);
        if (!source) {
            SetError(outError, "Cannot retrieve the generated mip", path);
            return false;
        }
        auto& mip = levels.emplace_back();
        mip.width = static_cast<std::uint32_t>(source->width);
        mip.height = static_cast<std::uint32_t>(source->height);
        const std::size_t pitch = source->width * 4u;
        mip.rgba.resize(pitch * source->height);
        for (std::size_t row = 0; row < source->height; ++row) {
            std::memcpy(mip.rgba.data() + row * pitch, source->pixels + row * source->rowPitch, pitch);
        }
    }
    texture.mips = std::move(levels);
    return true;
}

// 全ミップの画素データの合計バイト数を返す。メモリ使用量の見積もりに使う。
std::size_t DecodedTextureRGBA8::ByteSize() const
{
    std::size_t bytes = 0;
    for (const Mip& mip : mips) {
        bytes += mip.rgba.size();
    }
    return bytes;
}

// DDS ファイルが、CPU で RGBA8 に展開できない形式 (キューブマップ・配列・3D・HDR・BC6H 圧縮) かを返す。
// そのようなファイルは、GPU 側が直接読み込む経路を使う必要がある。拡張子が DDS 以外や読めない場合は false。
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

// 展開したミップを、GPU へ送る用の (先頭ポインター・幅・高さ) の並びに変換する。空や 0 サイズのミップがあれば false。
bool DecodedTextureRGBA8::ToMipData(std::vector<TextureMipData>& out) const
{
    out.clear();
    if (mips.empty()) {
        return false;
    }
    out.reserve(mips.size());
    for (const Mip& mip : mips) {
        if (mip.width == 0 || mip.height == 0 || mip.rgba.empty()) {
            return false;
        }
        out.push_back({ mip.rgba.data(), mip.width, mip.height });
    }
    return true;
}

// 画像ファイル (DDS / TGA / PNG・JPEG など) を読み込み、全ミップを RGBA8 (1 画素 4 バイト) に展開して out に入れる。
// dropTopLevels は画質を落とすために捨てる上位段の数 (大きい段から捨てる)。失敗時は理由を outError に入れて false。
bool DecodeTextureFileRGBA8(const std::string& path, DecodedTextureRGBA8& out, std::string* outError,
                            std::uint32_t dropTopLevels)
{
    out.mips.clear();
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

        DecodedTextureRGBA8::Mip& mip = out.mips.emplace_back();
        mip.width  = static_cast<std::uint32_t>(image->width);
        mip.height = static_cast<std::uint32_t>(image->height);
        // 行ごとにコピーして、隙間なく詰めた画素配列にする。元データは行の末尾に余白 (rowPitch) を持つことがあるため。
        const std::size_t rowBytes = static_cast<std::size_t>(mip.width) * 4u;
        mip.rgba.resize(rowBytes * mip.height);
        for (std::uint32_t row = 0; row < mip.height; ++row) {
            std::memcpy(mip.rgba.data() + row * rowBytes, image->pixels + row * image->rowPitch, rowBytes);
        }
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

// 法線マップの緑チャンネル (Y 方向) を反転する。OpenGL 形式と DirectX 形式で上下の向きが逆なため、取り込み時に合わせる。
void FlipTextureGreen(DecodedTextureRGBA8& texture)
{
    for (DecodedTextureRGBA8::Mip& mip : texture.mips) {
        for (std::size_t pixel = 1; pixel < mip.rgba.size(); pixel += 4) {
            mip.rgba[pixel] = static_cast<std::uint8_t>(255u - mip.rgba[pixel]);
        }
    }
}

// 画像を縦横それぞれ半分にする (ボックスフィルター: 2x2 の 4 画素を平均する方法)。
DecodedTextureRGBA8::Mip DownsampleRGBA8Box2x(const DecodedTextureRGBA8::Mip& source)
{
    DecodedTextureRGBA8::Mip result;
    result.width  = (std::max)(source.width / 2u, 1u);
    result.height = (std::max)(source.height / 2u, 1u);
    result.rgba.resize(static_cast<std::size_t>(result.width) * result.height * 4u);
    const auto texel = [&](std::uint32_t x, std::uint32_t y, std::uint32_t channel) -> std::uint32_t {
        x = (std::min)(x, source.width - 1u);
        y = (std::min)(y, source.height - 1u);
        return source.rgba[(static_cast<std::size_t>(y) * source.width + x) * 4u + channel];
    };
    for (std::uint32_t y = 0; y < result.height; ++y) {
        for (std::uint32_t x = 0; x < result.width; ++x) {
            for (std::uint32_t c = 0; c < 4; ++c) {
                // 2x2 の平均を四捨五入する。奇数幅の端は最後の列を重ねて使う。
                const std::uint32_t sum = texel(x * 2, y * 2, c) + texel(x * 2 + 1, y * 2, c)
                                        + texel(x * 2, y * 2 + 1, c) + texel(x * 2 + 1, y * 2 + 1, c);
                result.rgba[(static_cast<std::size_t>(y) * result.width + x) * 4u + c] =
                    static_cast<std::uint8_t>((sum + 2u) / 4u);
            }
        }
    }
    return result;
}

} // namespace fbzz::renderer
