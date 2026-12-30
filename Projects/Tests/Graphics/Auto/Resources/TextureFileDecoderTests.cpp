/// @file    TextureFileDecoderTests.cpp
/// @brief   画像ファイルの展開が、同じプロセスで何度でもでき、呼び出したスレッドの COM の状態を変えないことを GPU なしで検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note CTest は 1 件を 1 つのプロセスで動かす。前の読み込みが残した状態を試すには、1 件の中で続けて読む必要がある。
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/RHI/Resources/Textures/TextureFileDecoder.hpp>

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>

#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace fbzz::tests {
namespace {
/// @brief 2x1 の RGBA8 の PNG。画素は (200, 40, 10, 255) と (16, 96, 224, 255)。
constexpr std::uint8_t kPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0xF4, 0x22, 0x7F, 0x8A, 0x00, 0x00, 0x00, 0x11, 0x49,
    0x44, 0x41, 0x54, 0x78, 0xDA, 0x63, 0x38, 0xA1, 0xC1, 0xF5, 0x5F, 0x20, 0xE1, 0xC1, 0x7F, 0x00, 0x10, 0xB7, 0x04,
    0x49, 0x4B, 0x32, 0x8F, 0x24, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
};

class TextureFileDecoderTest : public testkit::Fixture {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_temp.IsValid());
        ASSERT_TRUE(util::file_io::WriteBinary(m_temp.File("two.png"), kPng, sizeof(kPng)));
    }

    [[nodiscard]] std::string PathOf(const char* name) const { return util::path_util::ToUtf8(m_temp.File(name)); }

    testkit::TempDir m_temp{"texture-file-decoder"}; ///< テストごとの画像の置き場。
};
} // namespace

/// @brief 続けて読んでも、毎回同じ画素になる。
/// @note 読み込みの後に COM が片付くと、DirectXTex が使い回す WIC のファクトリが無効になり、2 回目に不正なアクセスで落ちる。
TEST_F(TextureFileDecoderTest, DecodesAgainAfterThePreviousDecodeReleasedCom)
{
    const std::vector<std::uint8_t> expected = { 200, 40, 10, 255, 16, 96, 224, 255 };
    for (int attempt = 0; attempt < 3; ++attempt) {
        SCOPED_TRACE(::testing::Message() << "attempt=" << attempt);
        renderer::DecodedTextureMips decoded;
        std::string error;
        ASSERT_TRUE(renderer::DecodeTextureFileRGBA8(PathOf("two.png"), decoded, &error)) << error;
        ASSERT_EQ(decoded.mips.size(), 1u);
        EXPECT_EQ(decoded.mips[0].width, 2u);
        EXPECT_EQ(decoded.mips[0].height, 1u);
        EXPECT_EQ(decoded.mips[0].pixels, expected);
    }
}

/// @brief 無いファイルの読み込みも、続けて何度でも理由を付けて失敗する。
TEST_F(TextureFileDecoderTest, ReportsAMissingFileEveryTime)
{
    for (int attempt = 0; attempt < 3; ++attempt) {
        SCOPED_TRACE(::testing::Message() << "attempt=" << attempt);
        renderer::DecodedTextureMips decoded;
        std::string error;
        EXPECT_FALSE(renderer::DecodeTextureFileRGBA8(PathOf("missing.png"), decoded, &error));
        EXPECT_FALSE(error.empty());
    }
}

/// @brief 読み込んだ後のスレッドも、COM を STA で初期化できる。
/// @note 窓を作るスレッドは、画像を読んだ後に OleInitialize を呼ぶことがある。OLE のドラッグ＆ドロップは STA でしか動かない。
TEST_F(TextureFileDecoderTest, LeavesTheThreadFreeToEnterASingleThreadedApartment)
{
    HRESULT result = E_FAIL;
    bool decodedOk = false;
    std::thread([&] {
        renderer::DecodedTextureMips decoded;
        decodedOk = renderer::DecodeTextureFileRGBA8(PathOf("two.png"), decoded, nullptr);
        result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(result)) {
            CoUninitialize();
        }
    }).join();

    EXPECT_TRUE(decodedOk);
    EXPECT_EQ(result, S_OK);
}

} // namespace fbzz::tests
