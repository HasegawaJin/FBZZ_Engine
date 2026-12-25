/// @file    FlipbookAtlasBakerTests.cpp
/// @brief   画像列をアトラスへ並べるときに、コマの画素の値が変わらないことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-20
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Asset/Flipbook/Atlas/FlipbookAtlasBaker.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>
#include "../../../Fixtures/ColorMarkedPng.hpp"
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>

namespace fbzz::tests {
namespace {

/// @note BakeFlipbookAtlas は呼び出し元が COM を初期化する契約なので、テストが代わりに行う。
class FlipbookAtlasBakerTest : public testkit::Fixture {
protected:
    testkit::TempDir m_temp{"FlipbookAtlasBaker"}; ///< 入力画像と焼いた結果を置く一時フォルダー。
    HRESULT m_com = E_FAIL; ///< 初期化の結果。成功したときだけ後始末する。

    void SetUp() override
    {
        testkit::Fixture::SetUp();
        ASSERT_TRUE(m_temp.IsValid());
        m_com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ASSERT_TRUE(SUCCEEDED(m_com) || m_com == RPC_E_CHANGED_MODE);
    }
    void TearDown() override
    {
        if (SUCCEEDED(m_com)) {
            CoUninitialize();
        }
        testkit::Fixture::TearDown();
    }
};

/// @brief 色空間の印が付いたコマと付いていないコマを混ぜても、アトラスには同じ画素が並ぶ。
TEST_F(FlipbookAtlasBakerTest, CopiesStoredPixelsFromColorMarkedFrames)
{
    asset::FlipbookAtlasBakeSettings settings;
    settings.framePaths = {WriteMidtonePng(m_temp.File("plain.png"), PngColorMark::None),
        WriteMidtonePng(m_temp.File("srgb.png"), PngColorMark::Srgb),
        WriteMidtonePng(m_temp.File("gamma.png"), PngColorMark::Gamma)};
    settings.outputPath = m_temp.File("atlas.png").generic_string();
    settings.columns = 3;
    settings.generateTextureMeta = false;

    const auto result = asset::BakeFlipbookAtlas(settings);
    ASSERT_TRUE(result.success) << result.message;

    renderer::DecodedTextureMips atlas;
    std::string error;
    ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(settings.outputPath, atlas, &error)) << error;
    ASSERT_EQ(atlas.mips[0].width, 3u);
    ASSERT_EQ(atlas.mips[0].height, 1u);
    for (std::size_t frame = 0; frame < settings.framePaths.size(); ++frame) {
        SCOPED_TRACE(settings.framePaths[frame]);
        for (std::size_t channel = 0; channel < MIDTONE_PIXEL.size(); ++channel) {
            EXPECT_EQ(atlas.mips[0].pixels[frame * 4 + channel], MIDTONE_PIXEL[channel]) << channel;
        }
    }
}

/// @brief 新しく焼いたアトラスの .meta は、既定の最大辺で縮まないよう、GPU が扱える上限の大きさを許す。
TEST_F(FlipbookAtlasBakerTest, WritesMetadataThatKeepsTheBakedSize)
{
    asset::FlipbookAtlasBakeSettings settings;
    settings.framePaths = {WriteMidtonePng(m_temp.File("frame.png"), PngColorMark::None)};
    settings.outputPath = m_temp.File("atlas.png").generic_string();
    settings.columns = 1;

    const auto result = asset::BakeFlipbookAtlas(settings);
    ASSERT_TRUE(result.success) << result.message;

    asset::TextureAsset saved;
    ASSERT_TRUE(asset::TexDescSerializer{}.Load(settings.outputPath + ".meta", saved));
    EXPECT_EQ(saved.settings.maxSize, 16384u);
}

} // namespace
} // namespace fbzz::tests
