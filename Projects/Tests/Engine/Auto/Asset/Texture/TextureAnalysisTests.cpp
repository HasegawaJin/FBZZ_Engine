/// @file    TextureAnalysisTests.cpp
/// @brief   テクスチャ解析の特徴量が、画像ファイルに付いた色空間の印に左右されないことを確かめる。
/// @author  Hasegawa Jin
/// @date    2026-12-20
#include <TestKit/TestKit.hpp>
#include <TestKit/Support/TempDir.hpp>
#include <Engine/Asset/Texture/TextureAnalysis.hpp>
#include "../../../Fixtures/ColorMarkedPng.hpp"
#include <utility>
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>

namespace fbzz::tests {
namespace {

/// @note AnalyzeTexture は呼び出し元が COM を初期化する契約なので、テストが代わりに行う。
class TextureAnalysisTest : public testkit::Fixture {
protected:
    testkit::TempDir m_temp{"TextureAnalysis"}; ///< 調べる画像を置く一時フォルダー。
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

/// @brief 平均色は、印の有無によらず、保存された画素の値を 0..1 にしたものになる。
TEST_F(TextureAnalysisTest, MeasuresStoredPixelsOfColorMarkedImages)
{
    const std::pair<const char*, PngColorMark> cases[]{
        {"plain.png", PngColorMark::None}, {"srgb.png", PngColorMark::Srgb}, {"gamma.png", PngColorMark::Gamma}};

    for (const auto& [name, mark] : cases) {
        SCOPED_TRACE(name);
        const auto analysis = asset::AnalyzeTexture(WriteMidtonePng(m_temp.File(name), mark));
        ASSERT_TRUE(analysis.success) << analysis.message;
        for (std::size_t channel = 0; channel < 3; ++channel) {
            EXPECT_NEAR(analysis.averageColor[channel], MIDTONE_PIXEL[channel] / 255.0f, 1.0e-4f) << channel;
        }
        EXPECT_NEAR(analysis.alphaMean, MIDTONE_PIXEL[3] / 255.0f, 1.0e-4f);
    }
}

} // namespace
} // namespace fbzz::tests
