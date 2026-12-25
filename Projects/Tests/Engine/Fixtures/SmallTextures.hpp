/// @file    SmallTextures.hpp
/// @brief   大きさと形式の分かっている小さな画像を、テストでファイルに書く補助。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#pragma once
#include <Core/Util/FileIO.hpp>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <vector>

namespace fbzz::tests {

/// @brief 8x4 の PNG を書く。幅と高さが 4 の倍数なので、ミップを付ければ BC7 に圧縮できる。
/// @param[in] path 書き出し先。
/// @return 書けたら true。
[[nodiscard]] inline bool WriteStripedPng(const std::filesystem::path& path)
{
    static constexpr std::uint8_t BYTES[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x04, 0x08, 0x06, 0x00, 0x00, 0x00, 0xb3, 0xcd, 0x7e,
        0xf0, 0x00, 0x00, 0x00, 0x01, 0x73, 0x52, 0x47, 0x42, 0x00, 0xae, 0xce, 0x1c, 0xe9, 0x00, 0x00,
        0x00, 0x04, 0x67, 0x41, 0x4d, 0x41, 0x00, 0x00, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05, 0x00, 0x00,
        0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x0e, 0xc3, 0x00, 0x00, 0x0e, 0xc3, 0x01, 0xc7,
        0x6f, 0xa8, 0x64, 0x00, 0x00, 0x00, 0x1b, 0x49, 0x44, 0x41, 0x54, 0x18, 0x57, 0x63, 0x60, 0x60,
        0x60, 0xf8, 0x0f, 0x02, 0x78, 0x68, 0x0c, 0x01, 0x74, 0x1a, 0x43, 0x00, 0x9d, 0xc6, 0x10, 0x40,
        0xa1, 0x01, 0x15, 0x88, 0x4f, 0xb1, 0x29, 0xc7, 0xfc, 0x03, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
        0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    return util::file_io::WriteBinary(path, BYTES, sizeof(BYTES));
}

/// @brief 圧縮していない 32 ビットの TGA を書く。
/// @param[in] path 書き出し先。
/// @param[in] width 幅 [px]。
/// @param[in] height 高さ [px]。
/// @param[in] value 全ての画素の全ての成分に入れる値。
/// @return 書けたら true。
[[nodiscard]] inline bool WriteTga(const std::filesystem::path& path, std::uint16_t width, std::uint16_t height, std::uint8_t value)
{
    constexpr std::size_t HEADER_BYTES = 18;
    std::vector<std::uint8_t> bytes(HEADER_BYTES + static_cast<std::size_t>(width) * height * 4, value);
    std::memset(bytes.data(), 0, HEADER_BYTES);
    bytes[2] = 2; // 圧縮していないフルカラー画像。
    std::memcpy(bytes.data() + 12, &width, sizeof(width));
    std::memcpy(bytes.data() + 14, &height, sizeof(height));
    bytes[16] = 32; // 1 画素のビット数。
    bytes[17] = 0x28; // アルファ 8 ビット、左上から並ぶ。
    return util::file_io::WriteBinary(path, bytes.data(), bytes.size());
}

/// @brief DDS の画素の持ち方。
enum class DdsPixels : std::uint32_t {
    RGBA8 = 28, ///< DXGI_FORMAT_R8G8B8A8_UNORM。1 画素 4 バイト。
    RGBA16F = 10, ///< DXGI_FORMAT_R16G16B16A16_FLOAT。1 画素 8 バイト。
};

/// @brief DX10 ヘッダー付きの DDS を書く。
/// @param[in] path 書き出し先。
/// @param[in] size 幅と高さ [px]。
/// @param[in] mipLevels ミップの段数。
/// @param[in] pixels 画素の持ち方。
/// @param[in] cube true なら 6 面のキューブマップにする。
/// @return 書けたら true。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3ddds/dds-header DDS_HEADER structure
[[nodiscard]] inline bool WriteDds(const std::filesystem::path& path, std::uint32_t size, std::uint32_t mipLevels, DdsPixels pixels, bool cube)
{
    std::vector<std::uint32_t> header(37, 0);
    std::memcpy(header.data(), "DDS ", 4);
    header[1] = 124; // DDS_HEADER の大きさ。
    header[2] = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000; // CAPS, HEIGHT, WIDTH, PIXELFORMAT, MIPMAPCOUNT
    header[3] = size;
    header[4] = size;
    header[7] = mipLevels;
    header[19] = 32; // DDS_PIXELFORMAT の大きさ。
    header[20] = 0x4; // FOURCC
    std::memcpy(&header[21], "DX10", 4);
    header[27] = 0x1000 | (mipLevels > 1 ? 0x400008u : 0u); // TEXTURE, MIPMAP と COMPLEX
    header[28] = cube ? 0xFE00u : 0u; // CUBEMAP と 6 面全て
    header[32] = static_cast<std::uint32_t>(pixels);
    header[33] = 3; // D3D10_RESOURCE_DIMENSION_TEXTURE2D
    header[34] = cube ? 0x4u : 0u; // D3D10_RESOURCE_MISC_TEXTURECUBE
    header[35] = 1; // キューブマップの組の数。

    const std::size_t pixelBytes = pixels == DdsPixels::RGBA8 ? 4 : 8;
    std::size_t faceBytes = 0;
    for (std::uint32_t level = 0; level < mipLevels; ++level) {
        const std::size_t side = (size >> level) > 0 ? size >> level : 1;
        faceBytes += side * side * pixelBytes;
    }
    std::vector<std::uint8_t> bytes(header.size() * sizeof(std::uint32_t) + faceBytes * (cube ? 6 : 1), 0);
    std::memcpy(bytes.data(), header.data(), header.size() * sizeof(std::uint32_t));
    return util::file_io::WriteBinary(path, bytes.data(), bytes.size());
}

} // namespace fbzz::tests
