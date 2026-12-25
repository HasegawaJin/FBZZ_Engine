/// @file    TextureCompressionTests.cpp
/// @brief   ミップ列の BC7 変換、品質段の選択、キャッシュの形式と世代を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-19
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Asset/Streaming/TextureStreamCache.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <algorithm>
#include <stop_token>

namespace fbzz::tests {
namespace {

using renderer::TexturePixelFormat;

/// @brief 左半分が赤、右半分が青の正方形と、その縮小列を作る。
renderer::DecodedTextureMips MakeMips(std::uint32_t size)
{
    renderer::DecodedTextureMips texture;
    texture.sourceWidth = texture.sourceHeight = size;
    auto& base = texture.mips.emplace_back();
    base.width = base.height = size;
    for (std::uint32_t pixel = 0; pixel < size * size; ++pixel) {
        const bool left = pixel % size < size / 2;
        base.pixels.insert(base.pixels.end(), {static_cast<std::uint8_t>(left ? 220 : 10), 30,
                                              static_cast<std::uint8_t>(left ? 10 : 220), 255});
    }
    while (texture.mips.back().width > 1) {
        texture.mips.push_back(renderer::DownsampleRGBA8Box2x(texture.mips.back()));
    }
    return texture;
}

/// @brief 全段が 1/4 の大きさになり、4 に満たない段も 1 ブロックを持つ。
TEST(TextureCompressionTest, CompressesEveryMipToOneBytePerPixel)
{
    auto texture = MakeMips(16);

    ASSERT_TRUE(renderer::CompressTextureMips(texture, 24));

    EXPECT_EQ(texture.format, TexturePixelFormat::BC7);
    ASSERT_EQ(texture.mips.size(), 5u);
    EXPECT_EQ(texture.mips[0].pixels.size(), 256u);
    EXPECT_EQ(texture.mips[1].pixels.size(), 64u);
    EXPECT_EQ(texture.mips[2].pixels.size(), 16u);
    EXPECT_EQ(texture.mips[3].pixels.size(), 16u);
    EXPECT_EQ(texture.mips[4].pixels.size(), 16u);
}

/// @brief 使うスレッドの数を変えても、変換結果は 1 バイトも変わらない。
TEST(TextureCompressionTest, ProducesTheSameBytesForAnyThreadCount)
{
    // ブロックごとに違う色にして、複数の区切りに分かれる量の変換を作る。
    auto single = MakeMips(128);
    auto& pixels = single.mips[0].pixels;
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<std::uint8_t>(i * 7 + (i / 509) * 31);
    }
    auto parallel = single;

    ASSERT_TRUE(renderer::CompressTextureMips(single, 24, 1));
    ASSERT_TRUE(renderer::CompressTextureMips(parallel, 24, 4));

    ASSERT_EQ(parallel.mips.size(), single.mips.size());
    for (std::size_t level = 0; level < single.mips.size(); ++level) {
        EXPECT_EQ(parallel.mips[level].pixels, single.mips[level].pixels) << level;
    }
}

/// @brief GPU が受け取れない大きさとミップの無い画像は、失敗にせず RGBA8 のまま残す。
TEST(TextureCompressionTest, LeavesUnalignedAndSingleLevelImagesUncompressed)
{
    auto unaligned = MakeMips(16);
    unaligned.mips.erase(unaligned.mips.begin(), unaligned.mips.begin() + 3);
    ASSERT_EQ(unaligned.mips[0].width, 2u);
    ASSERT_TRUE(renderer::CompressTextureMips(unaligned, 24));
    EXPECT_EQ(unaligned.format, TexturePixelFormat::RGBA8);

    auto single = MakeMips(16);
    single.mips.resize(1);
    ASSERT_TRUE(renderer::CompressTextureMips(single, 24));
    EXPECT_EQ(single.format, TexturePixelFormat::RGBA8);
}

/// @brief 停止要求を受けたら、渡された画像を変えずに失敗を返す。
TEST(TextureCompressionTest, StopsWithoutChangingTheTexture)
{
    auto texture = MakeMips(16);
    const auto original = texture.mips[0].pixels;
    std::stop_source stop;
    stop.request_stop();
    std::string error;

    EXPECT_FALSE(renderer::CompressTextureMips(texture, 24, 2, stop.get_token(), &error));

    EXPECT_FALSE(error.empty());
    EXPECT_EQ(texture.format, TexturePixelFormat::RGBA8);
    EXPECT_EQ(texture.mips[0].pixels, original);
}

/// @brief 品質段を落としても、先頭の段は BC7 のブロックで割り切れる大きさに留まる。
TEST(TextureCompressionTest, SelectsOnlyBlockAlignedFirstMip)
{
    auto texture = MakeMips(16);
    EXPECT_EQ(asset::texturecache::SelectQuality(texture, 3).mips[0].width, 2u) << "RGBA8 は従来どおり";
    ASSERT_TRUE(renderer::CompressTextureMips(texture, 24));

    const auto half = asset::texturecache::SelectQuality(texture, 1);
    EXPECT_EQ(half.format, TexturePixelFormat::BC7);
    EXPECT_EQ(half.mips[0].width, 8u);
    const auto lowest = asset::texturecache::SelectQuality(texture, 4);
    EXPECT_EQ(lowest.mips[0].width, 4u);
    EXPECT_EQ(lowest.mips.size(), 3u);
}

/// @brief キャッシュを往復しても形式と中身が変わらず、品質段は SelectQuality と同じになる。
TEST(TextureCompressionTest, RoundTripsBc7ThroughTheCache)
{
    testkit::TempDir directory{"TextureCompression"};
    const auto cachePath = directory.File("square.fztc").generic_string();
    auto texture = MakeMips(16);
    ASSERT_TRUE(renderer::CompressTextureMips(texture, 24));
    ASSERT_TRUE(asset::texturecache::Write(cachePath, 7, texture, asset::texturecache::LOWEST_QUALITY));

    for (asset::AssetQuality quality = 0; quality <= asset::texturecache::LOWEST_QUALITY; ++quality) {
        SCOPED_TRACE(static_cast<int>(quality));
        const auto expected = asset::texturecache::SelectQuality(texture, quality);
        renderer::DecodedTextureMips cached;
        ASSERT_TRUE(asset::texturecache::ReadQuality(cachePath, 7, quality, cached));
        EXPECT_EQ(cached.format, TexturePixelFormat::BC7);
        ASSERT_EQ(cached.mips.size(), expected.mips.size());
        EXPECT_EQ(cached.mips[0].width, expected.mips[0].width);
        EXPECT_EQ(cached.mips[0].pixels, expected.mips[0].pixels);
    }
}

/// @brief 最大辺で縮めた画像の品質段は、元画像ではなく縮めた後の大きさから、ブロックで割り切れる段を選ぶ。
TEST(TextureCompressionTest, ReadsBlockAlignedQualitiesOfShrunkImages)
{
    testkit::TempDir directory{"TextureCompression"};
    const auto cachePath = directory.File("shrunk.fztc").generic_string();
    auto texture = MakeMips(16);
    texture.sourceWidth = texture.sourceHeight = 32;
    ASSERT_TRUE(renderer::CompressTextureMips(texture, 24));
    ASSERT_TRUE(asset::texturecache::Write(cachePath, 7, texture, asset::texturecache::LOWEST_QUALITY));

    for (asset::AssetQuality quality = 0; quality <= asset::texturecache::LOWEST_QUALITY; ++quality) {
        SCOPED_TRACE(static_cast<int>(quality));
        renderer::DecodedTextureMips cached;
        ASSERT_TRUE(asset::texturecache::ReadQuality(cachePath, 7, quality, cached, nullptr, 16));
        EXPECT_EQ(cached.mips[0].width, asset::texturecache::SelectQuality(texture, quality).mips[0].width);
        EXPECT_EQ(cached.sourceWidth, 32u);
    }
}

/// @brief 圧縮の指定を変えると世代が変わり、RGBA8 の世代は圧縮の項目に左右されない。
TEST(TextureCompressionTest, StampFollowsCompressionSettings)
{
    renderer::TextureMipSettings plain;
    renderer::TextureMipSettings fine = plain;
    fine.compressionTolerance = 6;
    EXPECT_EQ(asset::texturecache::MakeSourceStamp(1, 2, plain), asset::texturecache::MakeSourceStamp(1, 2, fine));

    renderer::TextureMipSettings compressed = plain;
    compressed.format = TexturePixelFormat::BC7;
    fine.format = TexturePixelFormat::BC7;
    EXPECT_NE(asset::texturecache::MakeSourceStamp(1, 2, plain), asset::texturecache::MakeSourceStamp(1, 2, compressed));
    EXPECT_NE(asset::texturecache::MakeSourceStamp(1, 2, fine), asset::texturecache::MakeSourceStamp(1, 2, compressed));
}

/// @brief BC7 を明示した画像だけが圧縮の対象になり、品質の指定が許す差を決める。
TEST(TextureCompressionTest, OnlyExplicitBc7RequestsCompression)
{
    asset::TextureImportSettings settings;
    for (const auto compression : {asset::TextureCompression::Auto, asset::TextureCompression::BC1, asset::TextureCompression::BC3,
             asset::TextureCompression::BC4, asset::TextureCompression::BC5, asset::TextureCompression::None}) {
        settings.compression = compression;
        EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/a.png").format, TexturePixelFormat::RGBA8);
    }

    settings.compression = asset::TextureCompression::BC7;
    settings.compressionQuality = asset::CompQuality::Normal;
    const auto normal = asset::ToTextureMipSettings(settings, "Assets/a.png");
    settings.compressionQuality = asset::CompQuality::High;
    const auto high = asset::ToTextureMipSettings(settings, "Assets/a.png");
    EXPECT_EQ(normal.format, TexturePixelFormat::BC7);
    EXPECT_LT(high.compressionTolerance, normal.compressionTolerance);
    EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/a.dds").format, TexturePixelFormat::RGBA8) << "DDS は自前のミップを使う";

    settings.flipGreen = true;
    EXPECT_EQ(asset::ToTextureMipSettings(settings, "Assets/a.png").format, TexturePixelFormat::RGBA8) << "緑の反転は RGBA8 の画素へかける";
}

} // namespace
} // namespace fbzz::tests
