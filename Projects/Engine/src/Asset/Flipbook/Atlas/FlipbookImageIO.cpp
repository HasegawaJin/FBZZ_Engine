/// @file    FlipbookImageIO.cpp
/// @brief   生成系アセットが共有する PNG と .meta の書き出しの実装。
/// @author  Hasegawa Jin
/// @date    2026-09-11
/// @note DirectXTex の WIC PNG エンコーダーに必要。
#pragma comment(lib, "ole32.lib")

#include "FlipbookImageIO.hpp"

#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <DirectXTex.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <cstring>
#include <system_error>

namespace fbzz::asset::detail {

std::filesystem::path FindAvailableBase(const std::filesystem::path& directory,
                                        std::string_view baseName,
                                        std::initializer_list<std::string_view> suffixes)
{
    for (int index = 0; index <= 9999; ++index) {
        std::string candidate(baseName);
        if (index > 0) {
            char number[8]{};
            std::snprintf(number, sizeof(number), "_%03d", index);
            candidate += number;
        }
        const std::filesystem::path base = directory / candidate;
        const bool occupied = std::any_of(std::begin(suffixes), std::end(suffixes),
            [&](const std::string_view suffix) {
                std::error_code error;
                return std::filesystem::exists(base.string() + std::string(suffix), error);
            });
        if (!occupied) {
            return base;
        }
    }
    return {};
}

bool SavePngRgba8(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                  std::span<const std::uint8_t> pixels, std::string& outError,
                  std::size_t rowPitch)
{
    const std::size_t packedPitch = static_cast<std::size_t>(width) * 4;
    const std::size_t sourcePitch = rowPitch != 0 ? rowPitch : packedPitch;
    if (width == 0 || height == 0 || sourcePitch < packedPitch
        || pixels.size() < sourcePitch * (height - 1) + packedPitch) {
        outError = "PNG pixel count does not match its dimensions: " + path.string();
        return false;
    }

    DirectX::ScratchImage image;
    HRESULT hr = image.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, 1);
    if (FAILED(hr)) {
        outError = "Cannot allocate the PNG output buffer.";
        return false;
    }
    const DirectX::Image* destination = image.GetImage(0, 0, 0);
    for (std::uint32_t y = 0; y < height; ++y) {
        std::memcpy(destination->pixels + static_cast<std::size_t>(y) * destination->rowPitch,
                    pixels.data() + static_cast<std::size_t>(y) * sourcePitch, packedPitch);
    }

    std::error_code directoryError;
    if (const std::filesystem::path parent = path.parent_path(); !parent.empty()) {
        std::filesystem::create_directories(parent, directoryError);
    }
    if (directoryError) {
        outError = "Cannot create the output directory: " + directoryError.message();
        return false;
    }

    // 既存 PNG を直接切り詰めず、隣の一時ファイルを完成してから置き換える。
    static std::atomic<unsigned long long> temporarySerial{ 0 };
    std::filesystem::path temporaryPath;
    std::error_code temporaryError;
    do {
        temporaryPath = path;
        temporaryPath += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"_"
            + std::to_wstring(GetCurrentThreadId()) + L"_"
            + std::to_wstring(temporarySerial.fetch_add(1, std::memory_order_relaxed));
        const bool temporaryExists = std::filesystem::exists(temporaryPath, temporaryError);
        if (temporaryError) {
            outError = "Cannot check the PNG temporary file name: "
                + util::path_util::ToUtf8(temporaryPath) + " (" + temporaryError.message() + ")";
            return false;
        }
        if (temporaryExists) {
            continue;
        }
        break;
    } while (true);

    hr = DirectX::SaveToWICFile(*destination, DirectX::WIC_FLAGS_NONE,
                                DirectX::GetWICCodec(DirectX::WIC_CODEC_PNG),
                                temporaryPath.wstring().c_str());
    if (FAILED(hr)) {
        char code[11]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
        outError = "Cannot write the PNG: " + util::path_util::ToUtf8(path) + " (HRESULT " + code + ")";
        std::error_code cleanupError;
        std::filesystem::remove(temporaryPath, cleanupError);
        if (cleanupError) {
            outError += " (cannot delete the temporary file: " + cleanupError.message() + ")";
        }
        return false;
    }
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-movefileexw MoveFileExW, MOVEFILE_REPLACE_EXISTING
    if (!MoveFileExW(temporaryPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD win32Error = GetLastError();
        char code[11]{};
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(win32Error));
        outError = "Cannot replace the PNG: " + util::path_util::ToUtf8(path) + " (Win32 " + code + ")";
        std::error_code cleanupError;
        std::filesystem::remove(temporaryPath, cleanupError);
        if (cleanupError) {
            outError += " (cannot delete the temporary file: " + cleanupError.message() + ")";
        }
        return false;
    }
    return true;
}

/// @note 既存 .meta の GUID と取込設定を引き継ぎ、Bake に必要な型・色空間・alpha・ミップ・Atlas 端設定を更新する。
bool SaveTextureMeta(const std::filesystem::path& sourcePath, TextureType type,
                     TextureCompression compression, AlphaMode alphaMode,
                     bool mipmaps, std::string& outError)
{
    TextureAsset texture;
    texture.sourcePath = util::path_util::ToUtf8(sourcePath);
    const std::string metaPath = MetaSidecarPath(util::path_util::ToUtf8(sourcePath));
    TexDescSerializer serializer;
    TextureAsset existing;
    const bool hasExistingSettings = util::file_io::Exists(metaPath) && serializer.Load(metaPath, existing);
    texture.settings = hasExistingSettings ? existing.settings : DefaultSettingsForType(type);
    texture.settings.type = type;
    if (!hasExistingSettings) {
        texture.settings.compression = compression;
    }
    texture.settings.alphaMode = alphaMode;
    texture.settings.mipmaps = mipmaps;
    if (!mipmaps) {
        texture.settings.wrapU = TextureWrap::Clamp;
        texture.settings.wrapV = TextureWrap::Clamp;
        texture.settings.filter = TextureFilter::Bilinear;
    }
    texture.settings.srgb = DefaultSettingsForType(type).srgb;
    if (!serializer.Save(texture, metaPath)) {
        outError = "Cannot write the texture .meta: " + metaPath;
        return false;
    }
    return true;
}

bool SaveFlipbookDds(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                      std::span<const std::uint8_t> pixels, std::uint32_t tileWidth, std::uint32_t tileHeight,
                      FlipbookMipContent content, FlipbookDdsCompression compression, std::string& outError,
                      const std::atomic<bool>* cancel)
{
    const auto cancelled = [cancel]() { return cancel && cancel->load(std::memory_order_relaxed); };
    if (cancelled()) {
        outError = "Canceled.";
        return false;
    }
    const std::vector<FlipbookMipLevel> levels =
        BuildFlipbookMips(pixels, width, height, tileWidth, tileHeight, content);
    if (cancelled()) {
        outError = "Canceled.";
        return false;
    }
    if (levels.empty()) {
        outError = "Not enough pixels to write to the DDS: " + path.string();
        return false;
    }
    DirectX::ScratchImage chain;
    if (FAILED(chain.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM, width, height, 1, levels.size()))) {
        outError = "Cannot allocate the DDS output buffer.";
        return false;
    }
    for (std::size_t level = 0; level < levels.size(); ++level) {
        if (cancelled()) {
            outError = "Canceled.";
            return false;
        }
        const DirectX::Image* image = chain.GetImage(level, 0, 0);
        const FlipbookMipLevel& source = levels[level];
        const std::size_t sourcePitch = static_cast<std::size_t>(source.width) * 4;
        for (std::uint32_t y = 0; y < source.height; ++y) {
            std::memcpy(image->pixels + static_cast<std::size_t>(y) * image->rowPitch,
                        source.rgba.data() + static_cast<std::size_t>(y) * sourcePitch, sourcePitch);
        }
    }

    const DirectX::ScratchImage* output = &chain;
    DirectX::ScratchImage compressed;
    if (width % 4 != 0 || height % 4 != 0) {
        compression = FlipbookDdsCompression::None;
    }
    if (compression != FlipbookDdsCompression::None) {
        const DXGI_FORMAT format =
            compression == FlipbookDdsCompression::BC5 ? DXGI_FORMAT_BC5_UNORM : DXGI_FORMAT_BC7_UNORM;
        const DirectX::TEX_COMPRESS_FLAGS flags = compression == FlipbookDdsCompression::BC7
            ? DirectX::TEX_COMPRESS_BC7_QUICK : DirectX::TEX_COMPRESS_DEFAULT;
        if (cancel == nullptr || tileWidth < 4 || tileHeight < 4
            || width % tileWidth != 0 || height % tileHeight != 0) {
            if (FAILED(DirectX::Compress(chain.GetImages(), chain.GetImageCount(), chain.GetMetadata(), format, flags,
                                         DirectX::TEX_THRESHOLD_DEFAULT, compressed))) {
                outError = "Cannot compress the DDS: " + path.string();
                return false;
            }
        } else {
            if (FAILED(compressed.Initialize2D(format, width, height, 1, levels.size()))) {
                outError = "Cannot allocate the DDS compression buffer.";
                return false;
            }
            // BC の各 4x4 ブロックは独立している。タイル単位に圧縮するとキャンセルを
            // 1 枚の巨大な DirectXTex::Compress が終わる前に受け付けられる。
            for (std::size_t level = 0; level < levels.size(); ++level) {
                const DirectX::Image* source = chain.GetImage(level, 0, 0);
                const DirectX::Image* destination = compressed.GetImage(level, 0, 0);
                const std::uint32_t mipTileWidth = tileWidth >> level;
                const std::uint32_t mipTileHeight = tileHeight >> level;
                for (std::uint32_t y = 0; y < source->height; y += mipTileHeight) {
                    for (std::uint32_t x = 0; x < source->width; x += mipTileWidth) {
                        if (cancelled()) {
                            outError = "Canceled.";
                            return false;
                        }
                        DirectX::Image tileImage{};
                        tileImage.width = mipTileWidth;
                        tileImage.height = mipTileHeight;
                        tileImage.format = DXGI_FORMAT_R8G8B8A8_UNORM;
                        tileImage.rowPitch = source->rowPitch;
                        tileImage.slicePitch = source->rowPitch * mipTileHeight;
                        tileImage.pixels = source->pixels + static_cast<std::size_t>(y) * source->rowPitch + x * 4;
                        DirectX::ScratchImage tileCompressed;
                        if (FAILED(DirectX::Compress(tileImage, format, flags,
                                                     DirectX::TEX_THRESHOLD_DEFAULT, tileCompressed))) {
                            outError = "Cannot compress the DDS tile: " + path.string();
                            return false;
                        }
                        const DirectX::Image* tileOutput = tileCompressed.GetImage(0, 0, 0);
                        const std::size_t blockRows = mipTileHeight / 4;
                        const std::size_t rowBytes = static_cast<std::size_t>(mipTileWidth / 4) * 16;
                        for (std::size_t row = 0; row < blockRows; ++row) {
                            std::memcpy(destination->pixels + (y / 4 + row) * destination->rowPitch
                                            + static_cast<std::size_t>(x / 4) * 16,
                                        tileOutput->pixels + row * tileOutput->rowPitch, rowBytes);
                        }
                    }
                }
            }
        }
        output = &compressed;
    }
    if (cancelled()) {
        outError = "Canceled.";
        return false;
    }
    if (FAILED(DirectX::SaveToDDSFile(output->GetImages(), output->GetImageCount(), output->GetMetadata(),
                                      DirectX::DDS_FLAGS_NONE, path.wstring().c_str()))) {
        outError = "Cannot write the DDS: " + path.string();
        return false;
    }
    return true;
}

bool SaveFlipbookMeta(const std::filesystem::path& sourcePath, TextureType type, TextureCompression compression,
                      AlphaMode alphaMode, std::string& outError)
{
    TextureAsset texture;
    texture.sourcePath = sourcePath.string();
    texture.settings = DefaultSettingsForType(type);
    texture.settings.compression = compression;
    texture.settings.alphaMode = alphaMode;
    texture.settings.mipmaps = true;
    texture.settings.maxSize = 16384;
    texture.settings.wrapU = TextureWrap::Clamp;
    texture.settings.wrapV = TextureWrap::Clamp;
    texture.settings.filter = TextureFilter::Trilinear;
    if (GetTextureTypeTraits(type).ldrLinearData) {
        texture.settings.srgb = false;
    }

    const std::string metaPath = MetaSidecarPath(sourcePath.string());
    TexDescSerializer serializer;
    if (!serializer.Save(texture, metaPath)) {
        outError = "Cannot write the texture .meta: " + metaPath;
        return false;
    }
    return true;
}

} // namespace fbzz::asset::detail
