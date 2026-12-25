/// @file    TextureMemoryEstimate.cpp
/// @brief   画像のヘッダーを読み、読み込み側と同じ規則でミップと圧縮を数える。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "../../Platform/ScopedComApartment.hpp"

#include <Graphics/RHI/Resources/Textures/TextureMemoryEstimate.hpp>
#include <Core/Util/StringUtils.hpp>

#include <DirectXTex.h>

#include <algorithm>

namespace fbzz::renderer {

namespace {

/// @brief ファイルの形式のまま載せるキューブマップの、画素形式の表示名を返す。
const char* NativeFormatName(DXGI_FORMAT format)
{
    switch (DirectX::MakeLinear(format)) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
        return "RGBA32F";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
        return "RGBA16F";
    case DXGI_FORMAT_R11G11B10_FLOAT:
        return "RG11B10F";
    case DXGI_FORMAT_R8G8B8A8_UNORM:
        return "RGBA8";
    case DXGI_FORMAT_BC1_UNORM:
        return "BC1";
    case DXGI_FORMAT_BC3_UNORM:
        return "BC3";
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
        return "BC6H";
    case DXGI_FORMAT_BC7_UNORM:
        return "BC7";
    default:
        return "DDS";
    }
}

/// @brief ファイルの形式のまま載せるキューブマップの、全段・全面のバイト数を求める。
/// @return 大きさを計算できない形式なら 0。
std::uint64_t MeasureNativeBytes(const DirectX::TexMetadata& metadata)
{
    // ミップは 1 段ごとに縦横が半分になる (1 より小さくはならない)。
    std::uint64_t bytes = 0;
    for (std::size_t level = 0; level < metadata.mipLevels; ++level) {
        const std::size_t width = (std::max)(metadata.width >> level, std::size_t{1});
        const std::size_t height = (std::max)(metadata.height >> level, std::size_t{1});
        // rowPitch は 1 行、slicePitch は 1 面のバイト数。圧縮形式では 4x4 画素のブロック単位で数えてくれる。
        std::size_t rowPitch = 0;
        std::size_t slicePitch = 0;
        if (FAILED(DirectX::ComputePitch(metadata.format, width, height, rowPitch, slicePitch))) {
            return 0;
        }
        // キューブマップの 6 面は、arraySize に 6 として入っている。
        bytes += static_cast<std::uint64_t>(slicePitch) * metadata.arraySize;
    }
    return bytes;
}

} // namespace

bool ReadTextureFileShape(const std::string& path, TextureFileShape& out, std::string* outError)
{
    // 画素は読まず、ファイルの先頭にある大きさと形式の記録だけを読む。4K の画像でも一瞬で済む。
    // PNG や JPEG を読む WIC は COM の上で動くので、読む間だけこのスレッドで COM を使える状態にする。
    const detail::ScopedComApartment apartment;
    const std::wstring widePath = util::StringUtils::ToWide(path);
    const std::string lowerPath = util::StringUtils::ToLowerCopy(path);
    const bool dds = lowerPath.ends_with(".dds");

    // 形式ごとの読み方は、本物の読み込み (DecodeTextureFileRGBA8) と同じ分け方にする。
    DirectX::TexMetadata metadata{};
    HRESULT result = E_FAIL;
    if (dds) {
        result = DirectX::GetMetadataFromDDSFile(widePath.c_str(), DirectX::DDS_FLAGS_NONE, metadata);
    } else if (lowerPath.ends_with(".tga")) {
        result = DirectX::GetMetadataFromTGAFile(widePath.c_str(), metadata);
    } else {
        result = DirectX::GetMetadataFromWICFile(widePath.c_str(), DirectX::WIC_FLAGS_NONE, metadata);
    }
    if (FAILED(result) || metadata.width == 0 || metadata.height == 0) {
        if (outError) {
            *outError = "Cannot read the image header: " + path;
        }
        return false;
    }

    TextureFileShape shape;
    shape.width = static_cast<std::uint32_t>(metadata.width);
    shape.height = static_cast<std::uint32_t>(metadata.height);
    shape.mipLevels = static_cast<std::uint32_t>((std::max)(metadata.mipLevels, std::size_t{1}));
    shape.automaticMips = SupportsAutomaticTextureMips(path);
    // キューブマップだけは RGBA8 へ展開されず、ファイルに入っている形式のまま GPU に載る。
    if (dds && metadata.IsCubemap()) {
        shape.nativeBytes = MeasureNativeBytes(metadata);
        shape.nativeFormat = NativeFormatName(metadata.format);
    }
    out = std::move(shape);
    return true;
}

TextureMemoryEstimate EstimateTextureMemory(const TextureFileShape& shape, const TextureMipSettings& settings)
{
    TextureMemoryEstimate estimate;
    estimate.extent = { shape.width, shape.height };
    estimate.mipLevels = shape.mipLevels;
    if (shape.nativeBytes != 0) {
        estimate.bytes = shape.nativeBytes;
        estimate.format = shape.nativeFormat;
        return estimate;
    }

    if (shape.mipLevels == 1) {
        // 最大辺を超える画像は、先に縮められる。ミップも圧縮も、縮めた後の画像から作られる。
        estimate.extent = FitTextureExtent(estimate.extent, settings.maxSize);

        // ミップを持たない PNG と JPEG には、1x1 になるまで半分ずつに縮めた段が足される。
        // 段の数は「長い辺を何回半分にすると 1 になるか」に、0 段目の 1 を足したもの。
        if (settings.enabled && shape.automaticMips) {
            for (std::uint32_t side = (std::max)(estimate.extent.width, estimate.extent.height); side > 1; side /= 2) {
                ++estimate.mipLevels;
            }
        }
    }

    // BC7 は 4x4 画素を 1 ブロックにまとめる圧縮。D3D12 は 0 段目の幅と高さが 4 の倍数であることを求めるので、
    // 合わない画像と、ミップの無い画像は、設定が BC7 でも RGBA8 のまま載る。
    const bool compressed = settings.format == TexturePixelFormat::BC7 && estimate.mipLevels >= 2
        && estimate.extent.width % TEXTURE_BLOCK_SIZE == 0 && estimate.extent.height % TEXTURE_BLOCK_SIZE == 0;
    const TexturePixelFormat format = compressed ? TexturePixelFormat::BC7 : TexturePixelFormat::RGBA8;
    estimate.format = compressed ? "BC7" : "RGBA8";
    for (std::uint32_t level = 0; level < estimate.mipLevels; ++level) {
        estimate.bytes += TextureMipBytes(format, (std::max)(estimate.extent.width >> level, 1u),
            (std::max)(estimate.extent.height >> level, 1u));
    }
    return estimate;
}

} // namespace fbzz::renderer
