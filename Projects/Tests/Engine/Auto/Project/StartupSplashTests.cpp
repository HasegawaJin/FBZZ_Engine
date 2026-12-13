/// @file    StartupSplashTests.cpp
/// @brief   起動表示から最初の通常フレームに引き渡す条件を検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#include <TestKit/TestKit.hpp>
#include <TestKit/Engine/EngineFixture.hpp>
#include <Engine/Core/Platform/StartupSplash.hpp>
#include "Core/Platform/SplashTransition.hpp"
#include <Engine/Project/SplashHandoff.hpp>
#include "Core/Platform/SplashPainter.hpp"
#include <fstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <objbase.h>

namespace fbzz::tests {
namespace {
using StartupSplashTest = testkit::EngineFixture;
using namespace core::splash_detail;

/// @brief 主画面を開かず、実際の WIC デコード・GDI 合成・サイズ変更を画素で検証する。
TEST_F(StartupSplashTest, LogoFadesInWithoutWhiteFramesAndStaysCentered)
{
    testkit::TempDir project("StartupSplash");
    ASSERT_TRUE(project.IsValid());
    std::error_code error;
    ASSERT_TRUE(std::filesystem::create_directory(project.File("Assets"), error));

    // 24 bit BMP の赤一画素。行末は 4 バイト境界に揃える。
    constexpr char BITMAP_BYTES[] =
        "BM\x3a\0\0\0\0\0\0\0\x36\0\0\0"
        "\x28\0\0\0\x01\0\0\0\x01\0\0\0\x01\0\x18\0"
        "\0\0\0\0\x04\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"
        "\0\0\xff\0";
    static_assert(sizeof(BITMAP_BYTES) - 1 == 58);
    core::SplashSettings settings;
    settings.logo = "Assets/Logo.bmp";
    settings.backgroundColor = "#112233";
    settings.indicator = core::SplashIndicator::NONE;
    {
        std::ofstream image(project.File(settings.logo), std::ios::binary);
        ASSERT_TRUE(image.write(BITMAP_BYTES, sizeof(BITMAP_BYTES) - 1));
    }

    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ASSERT_TRUE(SUCCEEDED(com) || com == RPC_E_CHANGED_MODE);
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP surface = CreateBitmap(320, 180, 1, 32, nullptr);
    const HGDIOBJ previous = SelectObject(dc, surface);
    {
        core::SplashPainter painter(settings, project.Path(), false, L"Test");
        painter.Paint(dc, 320, 180, L"", 0.0f, 0.0f);
        EXPECT_EQ(GetPixel(dc, 160, 90), RGB(17, 34, 51));
        painter.Paint(dc, 320, 180, L"", 0.5f, settings.fadeDuration);
        EXPECT_EQ(GetPixel(dc, 160, 90), RGB(255, 0, 0));
        EXPECT_EQ(GetPixel(dc, 130, 90), RGB(17, 34, 51));
        painter.Paint(dc, 160, 180, L"", 1.0f, 1.0f);
        EXPECT_EQ(GetPixel(dc, 80, 90), RGB(255, 0, 0));
        EXPECT_EQ(GetPixel(dc, 96, 90), RGB(17, 34, 51));
    }
    SelectObject(dc, previous);
    DeleteObject(surface);
    DeleteDC(dc);
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
}

TEST_F(StartupSplashTest, OnlyCompletedPresentBeginsFade)
{
    using renderer::PresentStatus;
    EXPECT_EQ(DecideHandoff(PresentStatus::NOT_PRESENTED), Handoff::WAIT);
    EXPECT_EQ(DecideHandoff(PresentStatus::OCCLUDED), Handoff::REVEAL_BEHIND);
    EXPECT_EQ(DecideHandoff(PresentStatus::FAILED), Handoff::FAIL);
    EXPECT_EQ(DecideHandoff(PresentStatus::PRESENTED), Handoff::FADE);
}

/// @brief 描画が成功しても、白い代替画像で描いたフレームではフェードを始めない。
TEST_F(StartupSplashTest, PresentedPlaceholderStaysBehindSplashUntilTexturesAreReady)
{
    using renderer::PresentStatus;
    EXPECT_EQ(DecideHandoff(PresentStatus::PRESENTED, true), Handoff::WAIT);
    EXPECT_EQ(DecideHandoff(PresentStatus::PRESENTED, false), Handoff::FADE);
    EXPECT_EQ(DecideHandoff(PresentStatus::FAILED, true), Handoff::FAIL);
    EXPECT_EQ(DecideHandoff(PresentStatus::OCCLUDED, true), Handoff::REVEAL_BEHIND);
    EXPECT_EQ(DecideHandoff(PresentStatus::NOT_PRESENTED, true), Handoff::WAIT);
}

/// @brief 経過時間だけでは待機を打ち切らず、進捗が止まった場合に限り通常表示へ戻す。
TEST_F(StartupSplashTest, TextureWaitResetsDeadlineOnProgressAndStopsWhenReady)
{
    TextureWait wait;
    const auto start = TextureWait::Clock::time_point{};
    constexpr auto NEAR_LIMIT = TextureWait::STALL_LIMIT - std::chrono::seconds(1);
    EXPECT_FALSE(wait.Update(0, start));
    EXPECT_TRUE(wait.Update(3, start));
    EXPECT_TRUE(wait.Update(2, start + NEAR_LIMIT));
    EXPECT_TRUE(wait.Update(2, start + NEAR_LIMIT * 2));
    EXPECT_TRUE(wait.Waiting());
    EXPECT_FALSE(wait.Update(0, start + NEAR_LIMIT * 2));
    EXPECT_FALSE(wait.Waiting());
    EXPECT_FALSE(wait.Stalled());

    TextureWait stuck;
    EXPECT_TRUE(stuck.Update(1, start));
    EXPECT_FALSE(stuck.Update(1, start + TextureWait::STALL_LIMIT));
    EXPECT_TRUE(stuck.Stalled());
    EXPECT_FALSE(stuck.Waiting());
    EXPECT_FALSE(stuck.Update(1, start + TextureWait::STALL_LIMIT * 2));
}

TEST_F(StartupSplashTest, MinimumTimeAndFadeHaveIndependentBoundaries)
{
    EXPECT_FLOAT_EQ(Opacity(0.1f, 0.4f, 0.5f), 1.0f);
    EXPECT_NEAR(Opacity(0.65f, 0.4f, 0.5f), 0.5f, 0.0001f);
    EXPECT_FLOAT_EQ(Opacity(1.0f, 0.4f, 0.5f), 0.0f);
    EXPECT_FLOAT_EQ(Opacity(0.0f, 0.0f, 0.0f), 0.0f);
    EXPECT_FLOAT_EQ(Opacity(0.1f, 0.4f, 0.0f), 1.0f);
}

TEST_F(StartupSplashTest, EditorPlaySkipsMinimumAndDisabledSplashHasNoPreview)
{
    core::SplashSettings settings;
    settings.minimumDuration = 4.0f;
    const auto play = core::StartupSplash::Game(settings, {}, L"Game", true);
    const auto product = core::StartupSplash::Game(settings, {}, L"Game", false);
    EXPECT_FLOAT_EQ(play.settings.minimumDuration, 0.0f);
    EXPECT_FLOAT_EQ(product.settings.minimumDuration, 4.0f);
    settings.enabled = false;
    EXPECT_FALSE(core::StartupSplash::Preview(settings, {}, L"Disabled"));
}
} // namespace
} // namespace fbzz::tests
