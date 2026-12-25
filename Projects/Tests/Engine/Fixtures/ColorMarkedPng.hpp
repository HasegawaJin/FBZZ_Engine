/// @file    ColorMarkedPng.hpp
/// @brief   色空間の印を付けた、中間の明るさの PNG をテストで作る補助。
/// @author  Hasegawa Jin
/// @date    2026-12-20
#pragma once
#include <Core/Util/FileIO.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iterator>
#include <string>
#include <vector>

namespace fbzz::tests {

/// @brief PNG に付ける色空間の印。どれも «画素は sRGB» という意味で、画素の値は変わらない。
enum class PngColorMark : std::uint8_t {
    None, ///< 印を付けない。
    Srgb, ///< sRGB チャンク。
    Gamma, ///< gAMA チャンクの 1/2.2。
};

/// @brief MakeMidtonePng が持つ唯一の画素 (RGBA)。白と黒は色の変換をしても値が変わらないので、中間の明るさを使う。
inline constexpr std::array<std::uint8_t, 4> MIDTONE_PIXEL{200, 128, 64, 100};

/// @brief MIDTONE_PIXEL だけを持つ 1x1 の PNG のバイト列を作る。
/// @param[in] mark 付ける印。
/// @return 符号化済みの PNG。画素のバイト列は mark によらず同じ。
[[nodiscard]] inline std::vector<std::uint8_t> MakeMidtonePng(PngColorMark mark)
{
    std::vector<std::uint8_t> bytes{
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4,
        0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x38, 0xd1, 0xe0, 0x90,
        0x02, 0x00, 0x05, 0x89, 0x01, 0xed, 0x45, 0xf1, 0xc4, 0xee, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45,
        0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    };
    // 印のチャンクは、PNG の署名 (8 バイト) と IHDR (25 バイト) の直後に入れる。末尾の 4 バイトは CRC。
    constexpr std::ptrdiff_t CHUNKS_AFTER_HEADER = 33;
    static constexpr std::uint8_t SRGB_CHUNK[] = {0, 0, 0, 1, 's', 'R', 'G', 'B', 0, 0xae, 0xce, 0x1c, 0xe9};
    static constexpr std::uint8_t GAMMA_CHUNK[] = {0, 0, 0, 4, 'g', 'A', 'M', 'A', 0, 0, 0xb1, 0x8f, 0x0b, 0xfc, 0x61, 0x05};
    if (mark == PngColorMark::Srgb) {
        bytes.insert(bytes.begin() + CHUNKS_AFTER_HEADER, std::begin(SRGB_CHUNK), std::end(SRGB_CHUNK));
    } else if (mark == PngColorMark::Gamma) {
        bytes.insert(bytes.begin() + CHUNKS_AFTER_HEADER, std::begin(GAMMA_CHUNK), std::end(GAMMA_CHUNK));
    }
    return bytes;
}

/// @brief MakeMidtonePng の結果をファイルへ書く。
/// @param[in] path 書き出し先。
/// @param[in] mark 付ける印。
/// @return path を UTF-8 の '/' 区切りにした文字列。
[[nodiscard]] inline std::string WriteMidtonePng(const std::filesystem::path& path, PngColorMark mark)
{
    const auto bytes = MakeMidtonePng(mark);
    util::file_io::WriteBinary(path, bytes.data(), bytes.size());
    return path.generic_string();
}

} // namespace fbzz::tests
