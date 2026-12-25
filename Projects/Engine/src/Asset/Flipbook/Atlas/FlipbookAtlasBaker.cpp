/// @file    FlipbookAtlasBaker.cpp
/// @brief   PNG等の画像列をRGBA8 Flipbook Atlasへ結合する実装。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#pragma comment(lib, "ole32.lib")

#include <Engine/Asset/Flipbook/Atlas/FlipbookAtlasBaker.hpp>

#include "FlipbookImageIO.hpp"

#include <Engine/Asset/Flipbook/Atlas/FlipbookMotionVectorEncoding.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>

#include <DirectXTex.h>
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <limits>
#include <utility>

namespace fbzz::asset {
namespace {

constexpr std::uint32_t kMaximumAtlasDimension = 16384;

FlipbookAtlasBakeResult Fail(std::string message)
{
    FlipbookAtlasBakeResult result;
    result.message = std::move(message);
    return result;
}

bool HasExtension(const std::filesystem::path& path, const wchar_t* extension)
{
    std::wstring value = path.extension().wstring();
    std::transform(value.begin(), value.end(), value.begin(),
                   [](wchar_t character) { return static_cast<wchar_t>(std::towlower(character)); });
    return value == extension;
}

bool LoadFrame(const std::filesystem::path& path, DirectX::ScratchImage& rgba,
               std::string& outError)
{
    DirectX::ScratchImage loaded;
    const std::wstring widePath = path.wstring();
    HRESULT hr = E_FAIL;
    if (HasExtension(path, L".dds")) {
        hr = DirectX::LoadFromDDSFile(widePath.c_str(), DirectX::DDS_FLAGS_NONE, nullptr, loaded);
    }
    else if (HasExtension(path, L".tga"))
        hr = DirectX::LoadFromTGAFile(widePath.c_str(), nullptr, loaded);
    else {
        hr = DirectX::LoadFromWICFile(widePath.c_str(), DirectX::WIC_FLAGS_NONE, nullptr, loaded);
    }
    if (FAILED(hr) || loaded.GetImageCount() == 0) {
        outError = "Cannot load image: " + path.string();
        return false;
    }
    // コマに sRGB の印が付いていると、下の Convert が色を線形へ直して暗くする。アトラスには保存された画素の値をそのまま並べるので、
    // 画素には触れずに、形式の名前だけを印の無いものへ付け替える (ゲームの読み込みの DecodeTextureFileRGBA8 と同じ扱い)。
    const DXGI_FORMAT storedFormat = DirectX::MakeLinear(loaded.GetMetadata().format);
    if (storedFormat != loaded.GetMetadata().format && !loaded.OverrideFormat(storedFormat)) {
        outError = "Cannot read the color format: " + path.string();
        return false;
    }

    const DirectX::Image* source = loaded.GetImage(0, 0, 0);
    hr = DirectX::Convert(*source, DXGI_FORMAT_R8G8B8A8_UNORM,
                          DirectX::TEX_FILTER_DEFAULT, DirectX::TEX_THRESHOLD_DEFAULT, rgba);
    if (FAILED(hr)) {
        outError = "Cannot convert to RGBA8: " + path.string();
        return false;
    }
    return true;
}

} // namespace

namespace {

/// @brief 入力フレーム・出力パス・上書き設定を確かめる。
/// @param[in] settings ベイク設定。
/// @return 問題があればその理由、無ければ空文字列。
std::string CheckAtlasBakeSettings(const FlipbookAtlasBakeSettings& settings)
{
    if (settings.framePaths.empty()) {
        return "There are no input frames.";
    }
    if (settings.outputPath.empty()) {
        return "The atlas output path is missing.";
    }

    const std::filesystem::path outputPath(settings.outputPath);
    if (!HasExtension(outputPath, L".png")) {
        return "The atlas output format must be PNG: " + settings.outputPath;
    }

    std::error_code fileError;
    if (std::filesystem::exists(outputPath, fileError) && !settings.overwrite) {
        return "The output path already exists: " + settings.outputPath;
    }
    if (fileError) {
        return "Cannot check the output path: " + fileError.message();
    }
    return {};
}

/// @brief アトラスへ並べるフレームの共通の寸法と並び。
struct AtlasFrameLayout {
    const DirectX::Image* firstImage = nullptr; ///< 読み込み済みの 1 枚目 (再読込を省く)。
    std::size_t frameWidth = 0; ///< フレームの幅 [px]。
    std::size_t frameHeight = 0; ///< フレームの高さ [px]。
    int columns = 1; ///< アトラスの列数。
    int frameCount = 0; ///< 並べるフレーム数。
};

/// @brief 全フレームを読み込み、左上から行優先でアトラスへ書き写す。
/// @param[in] framePaths フレーム画像のパス。
/// @param[in] layout フレームの寸法と並び。
/// @param[in,out] atlasImage 書き込み先のアトラス画像 (0 で初期化済み)。
/// @param[out] outError 失敗理由。
/// @return すべて並べられたら true。
bool CopyFramesIntoAtlas(const std::vector<std::string>& framePaths, const AtlasFrameLayout& layout,
                         const DirectX::Image& atlasImage, std::string& outError)
{
    for (int frameIndex = 0; frameIndex < layout.frameCount; ++frameIndex) {
        DirectX::ScratchImage current;
        const DirectX::Image* source = layout.firstImage;
        if (frameIndex > 0) {
            if (!LoadFrame(framePaths[static_cast<std::size_t>(frameIndex)], current, outError)) {
                return false;
            }
            source = current.GetImage(0, 0, 0);
        }
        if (source == nullptr || source->width != layout.frameWidth
            || source->height != layout.frameHeight) {
            outError = "Frame dimensions differ from the first frame: "
                + framePaths[static_cast<std::size_t>(frameIndex)];
            return false;
        }

        const std::size_t originX =
            static_cast<std::size_t>(frameIndex % layout.columns) * source->width;
        const std::size_t originY =
            static_cast<std::size_t>(frameIndex / layout.columns) * source->height;
        const std::size_t copyBytes = source->width * 4;
        for (std::size_t y = 0; y < source->height; ++y) {
            std::memcpy(atlasImage.pixels + (originY + y) * atlasImage.rowPitch + originX * 4,
                        source->pixels + y * source->rowPitch, copyBytes);
        }
    }
    return true;
}

} // namespace

FlipbookAtlasBakeResult BakeFlipbookAtlas(const FlipbookAtlasBakeSettings& settings)
{
    if (const std::string settingsError = CheckAtlasBakeSettings(settings); !settingsError.empty()) {
        return Fail(settingsError);
    }
    const std::filesystem::path outputPath(settings.outputPath);

    const int frameCount = static_cast<int>((std::min)(
        settings.framePaths.size(), static_cast<std::size_t>((std::numeric_limits<int>::max)())));
    const FlipbookGrid grid = ComputeFlipbookGrid(frameCount, settings.columns);
    const int columns = grid.columns;
    const int rows = grid.rows;

    DirectX::ScratchImage firstFrame;
    std::string loadError;
    if (!LoadFrame(settings.framePaths.front(), firstFrame, loadError)) {
        return Fail(loadError);
    }
    const DirectX::Image* firstImage = firstFrame.GetImage(0, 0, 0);
    if (firstImage == nullptr || firstImage->width == 0 || firstImage->height == 0) {
        return Fail("The first frame has invalid dimensions.");
    }
    const std::size_t frameWidth = firstImage->width;
    const std::size_t frameHeight = firstImage->height;

    if (frameWidth > kMaximumAtlasDimension / static_cast<std::uint32_t>(columns)
        || frameHeight > kMaximumAtlasDimension / static_cast<std::uint32_t>(rows)) {
        return Fail("The atlas exceeds the maximum size of 16384 px: "
                    + std::to_string(frameWidth * static_cast<std::size_t>(columns))
                    + "x" + std::to_string(frameHeight * static_cast<std::size_t>(rows)));
    }

    const std::size_t atlasWidth = frameWidth * static_cast<std::size_t>(columns);
    const std::size_t atlasHeight = frameHeight * static_cast<std::size_t>(rows);
    DirectX::ScratchImage atlas;
    HRESULT hr = atlas.Initialize2D(DXGI_FORMAT_R8G8B8A8_UNORM,
                                    atlasWidth, atlasHeight, 1, 1);
    if (FAILED(hr)) {
        return Fail("Cannot allocate the atlas output buffer.");
    }

    const DirectX::Image* atlasImage = atlas.GetImage(0, 0, 0);
    std::memset(atlasImage->pixels, 0, atlasImage->slicePitch);
    const AtlasFrameLayout frameLayout{ firstImage, frameWidth, frameHeight, columns, frameCount };
    if (!CopyFramesIntoAtlas(settings.framePaths, frameLayout, *atlasImage, loadError)) {
        return Fail(loadError);
    }

    std::string saveError;
    if (!detail::SavePngRgba8(outputPath, static_cast<std::uint32_t>(atlasWidth),
                              static_cast<std::uint32_t>(atlasHeight),
                              { atlasImage->pixels, atlasImage->slicePitch }, saveError,
                              atlasImage->rowPitch)) {
        return Fail(saveError);
    }
    // Mip なし。Atlas の Mip 生成は隣接フレームを混ぜて境界を汚す。
    const TextureImportSettings colorDefaults = DefaultSettingsForType(TextureType::Color);
    if (settings.generateTextureMeta
        && !detail::SaveTextureMeta(outputPath, TextureType::Color, colorDefaults.compression,
                                    colorDefaults.alphaMode, false, saveError)) {
        return Fail("The atlas was generated but its .meta cannot be written: " + saveError);
    }

    FlipbookAtlasBakeResult result;
    result.success = true;
    result.outputPath = outputPath.string();
    result.frameCount = frameCount;
    result.columns = columns;
    result.rows = rows;
    result.frameWidth = static_cast<std::uint32_t>(frameWidth);
    result.frameHeight = static_cast<std::uint32_t>(frameHeight);
    result.atlasWidth = static_cast<std::uint32_t>(atlasWidth);
    result.atlasHeight = static_cast<std::uint32_t>(atlasHeight);
    result.message = "Atlas generated: " + std::to_string(frameCount) + " frames / "
        + std::to_string(columns) + "x" + std::to_string(rows) + " / "
        + std::to_string(atlasWidth) + "x" + std::to_string(atlasHeight);
    return result;
}

} // namespace fbzz::asset
