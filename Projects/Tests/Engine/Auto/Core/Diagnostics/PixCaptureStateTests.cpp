/// @file    PixCaptureStateTests.cpp
/// @brief   独立した PixCaptureState が初期化済みフラグと検証結果を共有しないことを検証する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <TestKit/TestKit.hpp>
#include <Engine/Core/Diagnostics/PixCapture.hpp>
#include "../../../../../Engine/src/Core/Diagnostics/PixCaptureState.hpp"

namespace fbzz::tests {

class PixCaptureStateTest : public testkit::Fixture {};

/// @brief 片方の状態で初期化しても、もう片方は未初期化のままで、別の起動オプションを受け付ける。
TEST_F(PixCaptureStateTest, InitializationInOneStateDoesNotLeakIntoAnother)
{
    core::pix_capture_detail::PixCaptureState first;
    core::pix_capture_detail::PixCaptureState second;
    {
        core::pix_capture_detail::ScopedPixCaptureState scope(first);
        EXPECT_TRUE(core::InitializePixCapture(core::PixCaptureOptions{}));
        EXPECT_FALSE(core::GetPixCaptureStatus().requested);
    }
    EXPECT_TRUE(first.initialized);
    EXPECT_TRUE(first.initializationSucceeded);
    {
        core::pix_capture_detail::ScopedPixCaptureState scope(second);
        EXPECT_FALSE(second.initialized);
        // 要求ありで指定ディレクトリが絶対でなければ、別状態では「変更不可」にならず検証で失敗する。
        core::PixCaptureOptions relative;
        relative.requested = true;
        relative.installedDirectory = "relative";
        EXPECT_FALSE(core::InitializePixCapture(relative));
        EXPECT_TRUE(second.initialized);
        EXPECT_FALSE(second.initializationSucceeded);
    }
    EXPECT_TRUE(first.initializationSucceeded);
}

} // namespace fbzz::tests
