/// @file    ProfilerFrameSummary.cpp
/// @brief   フレーム時間の内訳・中央値・遅れの原因の判定。
/// @author  Hasegawa Jin
/// @date    2026-12-23
#include <Profiler/ProfilerFrameSummary.hpp>
#include <Profiler/AnalysisProfilerCpu.hpp>

#include <algorithm>
#include <cmath>
#include <string_view>

namespace fbzz::editor::detail {
namespace {

constexpr std::string_view SCHEDULER_MAIN_WAIT = "Scheduler main wait"; ///< メインスレッドがワーカーの完了を待った時間の区間名。
constexpr std::string_view SCHEDULER_QUEUE_WAIT = "Scheduler queue wait"; ///< 各ワーカーの着手待ちを合計した区間名。
constexpr double MIN_CHANGE_BUDGET_RATIO = 0.05; ///< 目標に対してこの割合に満たない増加は、揺れとして扱う。
constexpr double MIN_CHANGE_RATIO = 1.25; ///< 普段のこの倍率に満たない増加は、揺れとして扱う。

/// @brief メインスレッドが実際に使った時間を、重複なく 1 つずつ渡す。
/// @param[in] tree 1 フレームぶんの木。
/// @param[in] visit (ノード, 分類, 時間 [ms]) を受け取る関数。
template<class Visit>
void VisitMainThreadTime(const AnalysisProfTree& tree, const Visit& visit)
{
    for (const auto& node : tree.nodes) {
        if (!node.external) {
            // 子を含む時間を足すと同じ時間を何重にも数えるため、自己時間だけを渡す。
            if (node.selfAvailable) {
                visit(node, node.category.id, node.selfMs);
            }
            continue;
        }
        // 外部で測った時間はワーカーのもの。メインスレッドが実際に止まっていた «合流待ち» だけを渡す。
        if (node.totalAvailable && node.name == SCHEDULER_MAIN_WAIT) {
            visit(node, ProfilerCategoryId::WAITING, node.totalMs);
        }
    }
}

} // namespace

double MainThreadBreakdown::WorkMs() const
{
    return (std::max)(0.0, elapsedMs - Of(ProfilerCategoryId::WAITING));
}

MainThreadBreakdown BreakDownMainThread(const AnalysisProfTree& tree, double elapsedMs)
{
    MainThreadBreakdown result;
    if (tree.nodes.empty() || !std::isfinite(elapsedMs) || elapsedMs < 0.0) {
        return result;
    }

    double attributedMs = 0.0;
    VisitMainThreadTime(tree, [&](const AnalysisProfNode&, ProfilerCategoryId id, double ms) {
        result.categoryMs[static_cast<size_t>(id)] += ms;
        attributedMs += ms;
    });
    for (const auto& node : tree.nodes) {
        const bool worker = node.external && node.totalAvailable && node.name != SCHEDULER_QUEUE_WAIT && node.name != SCHEDULER_MAIN_WAIT;
        if (worker) {
            result.workerMs += node.totalMs;
        }
    }

    result.elapsedMs = elapsedMs;
    result.unattributedMs = (std::max)(0.0, elapsedMs - attributedMs);
    result.available = true;
    return result;
}

GroupBreakdown BreakDownGroups(const AnalysisProfTree& tree, ProfilerCategoryId category)
{
    GroupBreakdown result;
    VisitMainThreadTime(tree, [&](const AnalysisProfNode& node, ProfilerCategoryId id, double ms) {
        if (id != category) {
            return;
        }
        if (const auto group = ClassifyProfilerGroup(node.name, category)) {
            result.groupMs[static_cast<size_t>(*group)] += ms;
        } else {
            result.otherMs += ms;
        }
    });
    return result;
}

std::optional<double> FiniteMedian(std::vector<float> values)
{
    values.erase(std::remove_if(values.begin(), values.end(), [](float value) { return !std::isfinite(value); }), values.end());
    if (values.empty()) {
        return std::nullopt;
    }
    const auto middle = values.begin() + static_cast<std::ptrdiff_t>((values.size() - 1) / 2);
    std::nth_element(values.begin(), middle, values.end());
    return static_cast<double>(*middle);
}

MainThreadBreakdown MedianBreakdown(const std::deque<MainThreadBreakdown>& frames)
{
    MainThreadBreakdown result;
    const auto median = [&](auto read) {
        std::vector<float> values;
        values.reserve(frames.size());
        for (const auto& frame : frames) {
            if (frame.available) {
                values.push_back(static_cast<float>(read(frame)));
            }
        }
        return FiniteMedian(std::move(values));
    };

    const auto elapsed = median([](const MainThreadBreakdown& frame) { return frame.elapsedMs; });
    if (!elapsed) {
        return result;
    }
    result.available = true;
    result.elapsedMs = *elapsed;
    result.unattributedMs = median([](const MainThreadBreakdown& frame) { return frame.unattributedMs; }).value_or(0.0);
    result.workerMs = median([](const MainThreadBreakdown& frame) { return frame.workerMs; }).value_or(0.0);
    for (size_t index = 0; index < PROFILER_CATEGORY_COUNT; ++index) {
        result.categoryMs[index] = median([index](const MainThreadBreakdown& frame) { return frame.categoryMs[index]; }).value_or(0.0);
    }
    return result;
}

FrameBottleneck JudgeFrame(const ProfilerFrameTimes& times)
{
    const double limitMs = times.budgetMs * FRAME_BUDGET_TOLERANCE;
    if (times.FrameMs() <= limitMs) {
        return FrameBottleneck::WITHIN_BUDGET;
    }

    // 待ちは «相手が遅い» 結果なので、CPU の処理時間から除いて比べる。
    const bool cpuOver = times.cpuElapsedMs - times.cpuWaitMs > limitMs;
    const bool gpuOver = times.gpuMs.has_value() && *times.gpuMs > limitMs;
    if (cpuOver && gpuOver) {
        return FrameBottleneck::CPU_AND_GPU;
    }
    if (cpuOver) {
        return FrameBottleneck::CPU;
    }
    if (gpuOver) {
        return FrameBottleneck::GPU;
    }
    return times.gpuMs.has_value() ? FrameBottleneck::WAITING : FrameBottleneck::UNKNOWN;
}

std::optional<CategoryChange> FindLargestChange(const MainThreadBreakdown& current,
    const MainThreadBreakdown& baseline, double budgetMs)
{
    if (!current.available) {
        return std::nullopt;
    }

    CategoryChange heaviest;
    CategoryChange grown;
    double largestIncreaseMs = budgetMs * MIN_CHANGE_BUDGET_RATIO;
    for (const auto& category : ProfilerCategories()) {
        if (category.id == ProfilerCategoryId::WAITING) {
            continue;
        }
        const CategoryChange candidate{category.id, current.Of(category.id), baseline.Of(category.id), false};
        if (candidate.currentMs > heaviest.currentMs) {
            heaviest = candidate;
        }
        const double increaseMs = candidate.currentMs - candidate.baselineMs;
        const bool clearlyGrown = candidate.currentMs >= candidate.baselineMs * MIN_CHANGE_RATIO;
        if (baseline.available && clearlyGrown && increaseMs > largestIncreaseMs) {
            largestIncreaseMs = increaseMs;
            grown = candidate;
            grown.increased = true;
        }
    }

    if (grown.increased) {
        return grown;
    }
    if (heaviest.currentMs <= 0.0) {
        return std::nullopt;
    }
    return heaviest;
}

std::vector<size_t> FindHeavyFrames(const std::vector<float>& frameMs, double thresholdMs, size_t maxCount)
{
    std::vector<size_t> peaks;
    bool inRun = false;
    for (size_t index = 0; index < frameMs.size(); ++index) {
        // NaN との比較は偽になるので、未計測のフレームも区間の終わりとして扱われる。
        const bool heavy = static_cast<double>(frameMs[index]) >= thresholdMs;
        if (!heavy) {
            inRun = false;
            continue;
        }
        if (!inRun) {
            peaks.push_back(index);
            inRun = true;
        } else if (frameMs[index] > frameMs[peaks.back()]) {
            peaks.back() = index;
        }
    }

    std::stable_sort(peaks.begin(), peaks.end(), [&](size_t a, size_t b) { return frameMs[a] > frameMs[b]; });
    if (peaks.size() > maxCount) {
        peaks.resize(maxCount);
    }
    return peaks;
}

} // namespace fbzz::editor::detail
