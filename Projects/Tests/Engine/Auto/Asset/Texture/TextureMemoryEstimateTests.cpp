/// @file    TextureMemoryEstimateTests.cpp
/// @brief   ヘッダーだけから求めた GPU の量が、実際に展開・圧縮した結果と一致することを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include <Graphics/RHI/Resources/Textures/TextureMemoryEstimate.hpp>
#include <Core/Util/PathUtil.hpp>
#include "../../../Fixtures/SmallTextures.hpp"
#include <string>

namespace fbzz::tests {
namespace {

using renderer::TexturePixelFormat;

class TextureMemoryEstimateTest : public ::testing::Test {
protected:
    void SetUp() override { ASSERT_TRUE(m_temp.IsValid()); }

    [[nodiscard]] std::string PathOf(const char* name) const { return util::path_util::ToUtf8(m_temp.File(name)); }

    /// @brief ヘッダーからの見積もりと、読み込み側の処理を順に通した結果を比べる。
    void ExpectMatchesDecodedSize(const std::string& path, const renderer::TextureMipSettings& settings)
    {
        renderer::TextureFileShape shape;
        std::string error;
        ASSERT_TRUE(renderer::ReadTextureFileShape(path, shape, &error)) << error;
        const auto estimate = renderer::EstimateTextureMemory(shape, settings);

        renderer::DecodedTextureMips decoded;
        ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(path, decoded, &error)) << error;
        ASSERT_TRUE(renderer::PrepareTextureMipmaps(path, decoded, settings, &error)) << error;
        if (settings.format == TexturePixelFormat::BC7) {
            ASSERT_TRUE(renderer::CompressTextureMips(decoded, 24, 1, {}, &error)) << error;
        }
        EXPECT_EQ(shape.width, decoded.sourceWidth);
        EXPECT_EQ(shape.height, decoded.sourceHeight);
        EXPECT_EQ(estimate.extent.width, decoded.mips[0].width);
        EXPECT_EQ(estimate.extent.height, decoded.mips[0].height);
        EXPECT_EQ(estimate.mipLevels, decoded.mips.size());
        EXPECT_EQ(estimate.bytes, decoded.ByteSize());
        EXPECT_EQ(estimate.format, decoded.format == TexturePixelFormat::BC7 ? "BC7" : "RGBA8");
    }

    testkit::TempDir m_temp{"texture-memory-estimate"}; ///< テストごとの画像の置き場。
};

/// @brief ミップと圧縮の有無、最大辺で縮めるかを変えても、展開した結果と同じ量になる。
TEST_F(TextureMemoryEstimateTest, MatchesTheDecodedSizeForEveryPngSetting)
{
    ASSERT_TRUE(WriteStripedPng(m_temp.File("stripes.png")));
    for (const bool mipmaps : {true, false}) {
        for (const auto format : {TexturePixelFormat::RGBA8, TexturePixelFormat::BC7}) {
            for (const std::uint32_t maxSize : {0u, 8u, 4u}) {
                SCOPED_TRACE(::testing::Message() << "mipmaps=" << mipmaps << " format=" << static_cast<int>(format)
                    << " maxSize=" << maxSize);
                ExpectMatchesDecodedSize(PathOf("stripes.png"), {mipmaps, true, format, 24, maxSize});
            }
        }
    }
}

/// @brief ミップを作れない形式と、4 の倍数でない大きさは、設定が BC7 でも RGBA8 で数える。
TEST_F(TextureMemoryEstimateTest, KeepsImagesThatCannotBeCompressedAsRgba8)
{
    ASSERT_TRUE(WriteTga(m_temp.File("aligned.tga"), 16, 8, 90));
    ASSERT_TRUE(WriteTga(m_temp.File("odd.tga"), 7, 3, 90));

    ExpectMatchesDecodedSize(PathOf("aligned.tga"), {true, true, TexturePixelFormat::BC7});
    ExpectMatchesDecodedSize(PathOf("aligned.tga"), {true, true, TexturePixelFormat::BC7, 24, 8});
    ExpectMatchesDecodedSize(PathOf("odd.tga"), {true, true, TexturePixelFormat::BC7});
}

/// @brief 2D の DDS は、浮動小数で保存されていても、ファイルが持つミップを RGBA8 に展開した量で数える。
TEST_F(TextureMemoryEstimateTest, CountsTheMipsStoredInDds)
{
    ASSERT_TRUE(WriteDds(m_temp.File("stored.dds"), 8, 3, DdsPixels::RGBA8, false));
    ASSERT_TRUE(WriteDds(m_temp.File("float.dds"), 8, 3, DdsPixels::RGBA16F, false));

    ExpectMatchesDecodedSize(PathOf("stored.dds"), {true, true, TexturePixelFormat::BC7});
    ExpectMatchesDecodedSize(PathOf("float.dds"), {true, true, TexturePixelFormat::RGBA8});
}

/// @brief 環境光のキューブマップは展開されないので、ファイルの形式のまま 6 面ぶんを数える。
TEST_F(TextureMemoryEstimateTest, CountsEveryFaceOfCubemapsInTheStoredFormat)
{
    ASSERT_TRUE(WriteDds(m_temp.File("sky.dds"), 8, 2, DdsPixels::RGBA16F, true));
    renderer::TextureFileShape shape;

    ASSERT_TRUE(renderer::ReadTextureFileShape(PathOf("sky.dds"), shape));
    const auto estimate = renderer::EstimateTextureMemory(shape, {});

    EXPECT_EQ(estimate.bytes, (8u * 8u + 4u * 4u) * 8u * 6u);
    EXPECT_EQ(estimate.format, "RGBA16F");
}

/// @brief 画像として読めないファイルは、理由を返して出力を変えない。
TEST_F(TextureMemoryEstimateTest, RejectsBrokenImagesWithoutChangingTheOutput)
{
    ASSERT_TRUE(util::file_io::WriteText(m_temp.File("broken.png"), "not an image"));
    renderer::TextureFileShape shape;
    shape.width = 5;
    std::string error;

    EXPECT_FALSE(renderer::ReadTextureFileShape(PathOf("broken.png"), shape, &error));

    EXPECT_EQ(shape.width, 5u);
    EXPECT_FALSE(error.empty());
}

} // namespace
} // namespace fbzz::tests
