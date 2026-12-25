/// @file    ProfilerFrameSelection.cpp
/// @brief   フレームの所要時間と、フレームに対応する GPU 計測の解決。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Profiler/ProfilerFrameSelection.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>

#include <cmath>

namespace fbzz::editor::detail {
namespace {

constexpr size_t MAX_GPU_LATENCY_FRAMES = 8; ///< GPU の結果が遅れて届くとみなすフレーム数の上限。

} // namespace

std::optional<double> FrameDurationMs(const profiler::PerformanceSnapshot& frame, const profiler::PerformanceSnapshot& next)
{
    const bool consecutive = next.captureSessionId == frame.captureSessionId
        && next.applicationFrameSerial == frame.applicationFrameSerial + 1;
    const bool measured = next.wallFrameIntervalAvailable && std::isfinite(next.wallFrameIntervalMs) && next.wallFrameIntervalMs >= 0.0;
    if (!consecutive || !measured) {
        return std::nullopt;
    }
    return next.wallFrameIntervalMs;
}

std::vector<float> FrameDurationsMs(const PerformanceHistory& history)
{
    std::vector<float> durations;
    durations.reserve(history.frames.size());
    for (size_t index = 0; index < history.frames.size(); ++index) {
        const auto& frame = *history.frames[index];
        double durationMs = frame.cpuFrameElapsedMs;
        if (index + 1 < history.frames.size()) {
            durationMs = FrameDurationMs(frame, *history.frames[index + 1]).value_or(durationMs);
        }
        durations.push_back(static_cast<float>(durationMs));
    }
    return durations;
}

FrameGpu ResolveFrameGpu(const PerformanceHistory& history)
{
    FrameGpu result;
    if (!history.selected) {
        return result;
    }
    const uint64_t serial = history.selected->applicationFrameSerial;

    // GPU の結果は届いた時点のキャプチャに入る。選んだフレームより後ろを順に見る。
    const auto selected = std::find(history.frames.begin(), history.frames.end(), history.selected);
    size_t searched = 0;
    for (auto frame = selected; frame != history.frames.end() && searched <= MAX_GPU_LATENCY_FRAMES; ++frame, ++searched) {
        const auto& gpu = (*frame)->rendering.gpuProfiler;
        const bool matches = gpu.available && std::any_of(gpu.passes.begin(), gpu.passes.end(),
            [serial](const auto& pass) { return pass.metadata.applicationFrameSerial == serial; });
        if (matches) {
            return {*frame, &gpu, 0};
        }
    }

    // まだ届いていない場合は、選んだ時点の最新の計測を、何フレーム前のものかと一緒に返す。
    const auto& gpu = history.selected->rendering.gpuProfiler;
    if (!gpu.available) {
        return result;
    }
    const auto summary = SummarizeGpuDisplay(gpu, serial);
    result.owner = history.selected;
    result.snapshot = &gpu;
    result.age = summary.ageAvailable ? summary.youngestAge : 0;
    return result;
}

} // namespace fbzz::editor::detail
