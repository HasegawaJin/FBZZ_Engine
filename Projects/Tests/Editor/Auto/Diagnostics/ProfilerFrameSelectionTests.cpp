/// @file    ProfilerFrameSelectionTests.cpp
/// @brief   フレームの所要時間の対応、固定中の列の保持、遅れて届く GPU 計測の対応の契約。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <TestKit/TestKit.hpp>
#include <Profiler/ProfilerFrameSelection.hpp>
#include <utility>

namespace fbzz::tests {
namespace {

using editor::PerformanceCapture;
using editor::PerformanceHistory;

std::shared_ptr<const PerformanceCapture> Frame(uint64_t serial, double sincePreviousMs, double cpuMs, uint64_t gpuSerial = 0)
{
    PerformanceCapture frame;
    frame.available = true;
    frame.captureSessionId = 1;
    frame.applicationFrameSerial = serial;
    frame.wallFrameIntervalAvailable = true;
    frame.wallFrameIntervalMs = sincePreviousMs;
    frame.cpuFrameElapsedMs = cpuMs;
    if (gpuSerial != 0) {
        renderer::GpuPassProfile pass;
        pass.name = "GBuffer";
        pass.gpuMs = 2.0;
        pass.available = true;
        pass.physicalFrameSerial = gpuSerial;
        pass.metadata.applicationFrameSerial = gpuSerial;
        auto& gpu = frame.rendering.gpuProfiler;
        gpu.supported = true;
        gpu.available = true;
        gpu.physicalFrameSerial = gpuSerial;
        gpu.passes.push_back(std::move(pass));
    }
    return std::make_shared<const PerformanceCapture>(std::move(frame));
}

} /// @note namespace

class ProfilerFrameSelectionTest : public testkit::Fixture {};

/// @brief A heavy frame is charged to the frame that ran, not to the one after it.
TEST_F(ProfilerFrameSelectionTest, HeavyFrameIsChargedToTheFrameThatRanNotToTheOneAfterIt)
{
    PerformanceHistory history;
    history.frames = {Frame(10, 16.0, 9.0), Frame(11, 16.5, 31.0), Frame(12, 34.0, 9.0), Frame(13, 16.1, 8.0)};

    const auto durations = editor::detail::FrameDurationsMs(history);

    EXPECT_EQ(durations, (std::vector<float>{16.5f, 34.0f, 16.1f, 8.0f}));
}

/// @brief Does not take an interval across a gap or another session.
TEST_F(ProfilerFrameSelectionTest, DoesNotTakeAnIntervalAcrossAGapOrAnotherSession)
{
    auto restarted = std::make_shared<PerformanceCapture>(*Frame(13, 16.0, 7.0));
    restarted->captureSessionId = 2;

    EXPECT_FALSE(editor::detail::FrameDurationMs(*Frame(10, 16.0, 9.0), *Frame(12, 500.0, 9.0)).has_value());
    EXPECT_FALSE(editor::detail::FrameDurationMs(*Frame(12, 16.0, 9.0), *restarted).has_value());
}

/// @brief Freezing keeps the visible frames while the capture goes on.
TEST_F(ProfilerFrameSelectionTest, FreezingKeepsTheVisibleFramesWhileTheCaptureGoesOn)
{
    PerformanceHistory live;
    PerformanceHistory view;
    live.frames = {Frame(1, 16.0, 9.0), Frame(2, 16.0, 9.0), Frame(3, 16.0, 9.0)};
    live.selected = live.frames[1];
    live.frozen = true;
    editor::detail::CopyHistoryForView(live, view);

    // 固定中も収集は続き、古いフレームは収集側の履歴から流れていく。
    const auto kept = view.frames.front();
    live.frames.pop_front();
    live.frames.push_back(Frame(4, 16.0, 9.0));
    editor::detail::CopyHistoryForView(live, view);
    ASSERT_EQ(view.frames.size(), 3u);
    EXPECT_EQ(view.frames.front(), kept);

    // 流れて消えたフレームも、画面の列にあるうちは選べる。
    live.selected = kept;
    editor::detail::CopyHistoryForView(live, view);
    EXPECT_EQ(view.selected, kept);
    EXPECT_EQ(view.frames.front(), kept);

    // 固定した後に届いたフレームを選ぶと、それを含む列へ替わる。
    live.selected = live.frames.back();
    editor::detail::CopyHistoryForView(live, view);
    EXPECT_EQ(view.frames.back(), live.selected);

    live.frozen = false;
    live.frames.push_back(Frame(5, 16.0, 9.0));
    editor::detail::CopyHistoryForView(live, view);
    EXPECT_EQ(view.frames.size(), live.frames.size());
}

/// @brief Finds the late GPU result for the selected frame and reports age otherwise.
TEST_F(ProfilerFrameSelectionTest, FindsTheLateGpuResultForTheSelectedFrameAndReportsAgeOtherwise)
{
    PerformanceHistory history;
    history.frames = {Frame(10, 16.0, 9.0, 7), Frame(11, 16.0, 9.0, 8), Frame(12, 16.0, 9.0, 9), Frame(13, 16.0, 9.0, 10)};

    history.selected = history.frames[0];
    const auto matched = editor::detail::ResolveFrameGpu(history);
    ASSERT_NE(matched.snapshot, nullptr);
    EXPECT_EQ(matched.owner, history.frames[3]);
    EXPECT_EQ(matched.age, 0u);

    history.selected = history.frames[3];
    const auto late = editor::detail::ResolveFrameGpu(history);
    ASSERT_NE(late.snapshot, nullptr);
    EXPECT_EQ(late.age, 3u);

    history.selected = Frame(20, 16.0, 9.0);
    EXPECT_EQ(editor::detail::ResolveFrameGpu(history).snapshot, nullptr);
}

/// @brief Matches another history by frame number, or the nearest earlier one.
TEST_F(ProfilerFrameSelectionTest, MatchesAnotherHistoryByFrameNumberOrTheNearestEarlierOne)
{
    PerformanceHistory history;
    history.frames = {Frame(10, 16.0, 9.0), Frame(12, 16.0, 9.0), Frame(14, 16.0, 9.0)};

    EXPECT_EQ(editor::detail::FrameAtOrBefore(history, 12), history.frames[1]);
    EXPECT_EQ(editor::detail::FrameAtOrBefore(history, 13), history.frames[1]);
    EXPECT_EQ(editor::detail::FrameAtOrBefore(history, 9), nullptr);
}

} /// @note namespace fbzz::tests
