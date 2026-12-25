/// @file    ProfilerView_State.cpp
/// @brief   Profiler の表示状態の生成・破棄・毎フレーム更新 (所有履歴から CPU / メモリ / GPU の派生表示行と «普段» の値を作る)。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <memory>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr double BASELINE_REFRESH_MS = 500.0; ///< 計測中に «普段» を計算し直す間隔 [ms]。
constexpr double SPIKE_BUDGET_RATIO = 1.5; ///< 目標フレーム時間のこの倍率を超えたフレームを重いとみなす。
constexpr double LIVE_REFRESH_MS = 200.0; ///< 固定していない間、表示するフレームを替える間隔 [ms]。数字を読めるようにするため。
constexpr size_t LIVE_DELAY_FRAMES = 4; ///< 固定していない間、最新から何フレーム前を出すか。GPU の結果と所要時間が揃うのを待つ。
/// @note 表示フレームは LIVE_REFRESH_MS ごとに進むので、溜まった十数フレームを一度に集計すると、そのフレームだけ 10 ms ほど延びる。
constexpr size_t MAX_LIVE_CPU_FRAMES = 4; ///< 固定していない間、CPU の系列へ 1 回に反映するフレーム数の上限。

ProfilerCategory ClassifyRecord(const profiler::ProfileRecord& record)
{
    return detail::ClassifyProfilerScope(record.name, record.category);
}

std::string DisplayContext(const renderer::GpuProfilerViewMetadata& view, bool gpu)
{
    std::string result = std::to_string(view.sceneGeneration);
    if (gpu) {
        result += "/" + std::to_string(view.viewId) + "/" + std::to_string(view.outputId)
            + "/" + std::to_string(view.outputGeneration);
    }
    return result;
}

/// @brief 選択フレームの木から、CPU の表示行を作る。
std::vector<CpuDisplayRow> BuildCpuRows(const AnalysisProfTree& tree)
{
    std::vector<std::string> parents(tree.nodes.size());
    for (const auto& node : tree.nodes) {
        for (const int child : node.children) {
            parents[static_cast<size_t>(child)] = node.key;
        }
    }

    std::vector<CpuDisplayRow> rows;
    rows.reserve(tree.nodes.size() + tree.flat.size());
    for (size_t index = 0; index < tree.nodes.size(); ++index) {
        const auto& node = tree.nodes[index];
        rows.push_back({node.key, node.name, parents[index], node.category, node.totalMs, node.selfMs,
            node.calls, node.depth, node.totalAvailable, node.selfAvailable, node.external, false});
    }
    for (const auto& row : tree.flat) {
        rows.push_back({row.key, row.name, {}, row.category, row.totalMs, row.selfMs,
            row.calls, 0, row.totalAvailable, row.selfAvailable, row.external, true});
    }
    return rows;
}

/// @brief 保持している表示行から、直前まで見えていた行も含む木を組み直す。
/// @note 名前は cpuRows の文字列を参照する。次に cpuRows を更新するまで有効。
void RebuildVisibleTree(ProfilerViewState& st)
{
    st.visibleProfTree = {};
    st.visibleProfTree.frameMs = st.profTree.frameMs;
    std::unordered_map<std::string_view, int> indices;
    const auto fill = [](auto& item, const auto& entry) {
        const CpuDisplayRow& row = entry.value;
        item.name = row.name.c_str();
        item.category = row.category;
        item.key = row.key;
        item.totalMs = row.totalMs;
        item.selfMs = row.selfMs;
        item.calls = row.calls;
        item.external = row.external;
        item.present = entry.present;
        item.totalAvailable = entry.present && row.totalAvailable;
        item.selfAvailable = entry.present && row.selfAvailable;
    };
    for (const auto& entry : st.cpuRows.Rows()) {
        if (entry.value.flat) {
            AnalysisProfFlatRow item;
            fill(item, entry);
            st.visibleProfTree.flat.push_back(std::move(item));
            continue;
        }
        AnalysisProfNode item;
        fill(item, entry);
        item.depth = entry.value.depth;
        indices.emplace(entry.value.key, static_cast<int>(st.visibleProfTree.nodes.size()));
        st.visibleProfTree.nodes.push_back(std::move(item));
    }

    // 親がまだ残っている行だけを子としてつなぎ、親を失った行は最上位へ出す。
    for (const auto& entry : st.cpuRows.Rows()) {
        if (entry.value.flat) {
            continue;
        }
        const int index = indices.at(entry.value.key);
        const auto parent = indices.find(entry.value.parentKey);
        if (parent == indices.end()) {
            st.visibleProfTree.roots.push_back(index);
        } else {
            st.visibleProfTree.nodes[static_cast<size_t>(parent->second)].children.push_back(index);
        }
    }
    std::erase_if(st.cpuExpanded, [&](const auto& item) { return !indices.contains(item.first); });
}

void SyncDisplayRows(ProfilerViewState& st)
{
    const auto& history = st.performance;
    if (!history.selected) {
        if (!st.cpuRows.Rows().empty() || !st.gpuRows.Rows().empty()) {
            ClearDisplayRows(st);
        }
        return;
    }
    if (st.displaySource.lock() == history.selected && st.displayFrozen == history.frozen) {
        return;
    }
    st.displaySource = history.selected;
    st.displayFrozen = history.frozen;

    // CPU: シーンか収集範囲が変わったら、別の計測として行の同一性を捨てる。
    const auto& frame = *history.selected;
    const uint64_t cpuGeneration = st.cpuRows.Generation();
    const auto& filter = frame.captureFilter;
    const std::string cpuContext = DisplayContext(frame.rendering.gpuCurrentView, false)
        + "/" + std::to_string(filter.category.size()) + ":" + filter.category
        + "/" + std::to_string(filter.scope.size()) + ":" + filter.scope;
    st.cpuRows.Update(frame.captureSessionId, frame.applicationFrameSerial, cpuContext, history.frozen, BuildCpuRows(st.profTree));
    if (cpuGeneration != st.cpuRows.Generation()) {
        st.filter.selectedKey.clear();
        st.cpuTreeOrder.Clear();
        st.cpuFlatOrder.Clear();
        st.cpuExpanded.clear();
    }
    RebuildVisibleTree(st);

    // GPU: 選んだフレームに対応する計測を探し、ビューか装置が変わったら行の同一性を捨てる。
    const detail::FrameGpu resolved = detail::ResolveFrameGpu(history);
    const uint64_t gpuGeneration = st.gpuRows.Generation();
    std::string gpuContext = DisplayContext(frame.rendering.gpuCurrentView, true);
    std::vector<detail::GpuDisplayRow> rows;
    if (resolved.snapshot) {
        gpuContext += "/device/" + std::to_string(resolved.snapshot->deviceEpoch);
        rows = detail::BuildGpuDisplayRows(*resolved.snapshot);
    }
    st.gpuRows.Update(frame.captureSessionId, frame.applicationFrameSerial, gpuContext, history.frozen, rows);
    if (gpuGeneration != st.gpuRows.Generation()) {
        st.renderHistory.selectedPass.clear();
        st.gpuOrder.Clear();
    }
}

/// @brief «普段» の計算結果を、古くなっていれば捨てる。
/// @note 計測中は毎フレーム履歴が動く。数字がちらつかないよう、計算し直す間隔を空ける。
void ExpireBaselines(ProfilerViewState& st, bool frozen, bool historyChanged)
{
    const double nowMs = ImGui::GetTime() * 1000.0;
    const bool due = frozen || nowMs >= st.baselineRefreshMs;
    if (historyChanged && due) {
        st.cpuBaselines.clear();
        st.gpuBaselines.clear();
        st.baselineRefreshMs = nowMs + BASELINE_REFRESH_MS;
    }
}

/// @note GPU 履歴は同名パスでもビューと全世代で分け、同じ遅延結果を複数の CPU フレームで数えない。
constexpr size_t GPU_HISTORY_BUDGET = 2 * 1024 * 1024;

constexpr size_t MAX_GPU_SERIES = 512;

constexpr size_t GPU_SERIES_OVERHEAD = sizeof(decltype(RenderingHistoryState::passGpuMs)::value_type) + 128;

size_t GpuSeriesBytes(const std::string& key, const std::vector<RenderingSample>& values)
{
    return key.capacity() + 1 + GPU_SERIES_OVERHEAD + values.capacity() * sizeof(RenderingSample);
}

size_t GpuHistoryBaseBytes(ProfilerViewState& st)
{
    // 固定枠は observedFrames の deque/map と作業領域を含む。bucket は MSVC の 2 iterator/slot を上限として数える。
    return 16 * 1024 + st.renderHistory.passGpuMs.bucket_count() * sizeof(void*) * 2;
}

bool RetireOldestGpuSeries(ProfilerViewState& st, size_t& bytes)
{
    if (st.renderHistory.passGpuMs.empty()) {
        return false;
    }
    const auto oldest = std::min_element(st.renderHistory.passGpuMs.begin(), st.renderHistory.passGpuMs.end(),
        [](const auto& a, const auto& b) { return a.second.front().observedSerial < b.second.front().observedSerial; });
    bytes -= GpuSeriesBytes(oldest->first, oldest->second);
    st.renderHistory.passGpuMs.erase(oldest);
    st.renderHistory.budgetLimited = true;
    return true;
}

/// @note 新しい文字列・系列・sample の確保前に退役する。大きい key 単体で予算を満たせない場合は派生履歴だけを拒否する。
bool MakeRoomForGpuHistory(ProfilerViewState& st, size_t incomingBytes, size_t& bytes)
{
    if (incomingBytes > GPU_HISTORY_BUDGET - GpuHistoryBaseBytes(st)) {
        st.renderHistory.budgetLimited = true;
        return false;
    }
    while (bytes > GPU_HISTORY_BUDGET - incomingBytes)
        if (!RetireOldestGpuSeries(st, bytes)) {
            return false;
        }
    return true;
}

/// @brief 選択フレームの木と、CPU の履歴の系列を更新する。
void SyncCpuView(ProfilerViewState& st)
{
    const auto& history = st.performance;
    if (!history.selected || st.treeSource.lock() != history.selected) {
        st.profTree = {};
        if (history.selected) {
            st.profTree = detail::BuildRecordedProfTree(*history.selected, ClassifyRecord);
        }
        st.treeSource = history.selected;
    }
    const size_t limit = static_cast<size_t>((std::max)(1, st.display.historyFrameLimit));
    const auto append = [&](const PerformanceCapture& frame) {
        if (history.selected.get() == &frame) {
            detail::PushAnalysisProfHistory(st.profHistory, st.profTree, frame.cpuFrameElapsedMs, limit);
        } else {
            detail::PushAnalysisProfHistory(st.profHistory, detail::BuildRecordedProfTree(frame, ClassifyRecord), frame.cpuFrameElapsedMs, limit);
        }
    };
    const auto reset = [&] {
        // 読み取り位置 (cursor) は ProjectSelectedHistory が更新するので、値だけを捨てる。
        const auto cursor = st.profHistory.cursor;
        st.profHistory = {};
        st.profHistory.cursor = cursor;
    };
    const size_t maxFrames = history.frozen ? (std::numeric_limits<size_t>::max)() : MAX_LIVE_CPU_FRAMES;
    const bool changed = detail::ProjectSelectedHistory(history, st.profHistory.cursor, limit, append, reset, maxFrames);
    if (changed) {
        detail::UpdateAnalysisProfStats(st.profHistory);
    }
    ExpireBaselines(st, history.frozen, changed);
}

/// @brief メモリの履歴から、タグ別の使用量の系列を更新する。
void SyncMemoryView(ProfilerViewState& st)
{
    const auto append = [&](const MemoryProfileSnapshot& frame) {
        for (const auto& tag : frame.tags) {
            auto& values = st.memHistory.tagUsedMB[tag.name];
            values.push_back(static_cast<float>(tag.stats.used) / (1024.0f * 1024.0f));
            while (values.size() > MemoryHistoryState::MAX_FRAMES) {
                values.pop_front();
            }
        }
    };
    const auto reset = [&] {
        st.memHistory.tagUsedMB.clear();
        st.memHistory.autoFit = true;
    };
    detail::ProjectSelectedHistory(st.memory, st.memHistory.cursor, MemoryHistoryState::MAX_FRAMES, append, reset);
}

/// @brief 描画の履歴から、GPU パスの系列を更新する。
void SyncGpuView(ProfilerViewState& st)
{
    detail::ProjectSelectedHistory(st.performance, st.renderHistory.cursor, RenderingHistoryState::MAX_FRAMES,
        [&](const PerformanceCapture& frame) {
            // 最大系列数を先に予約し、sample 挿入時の bucket 再確保による一時増幅を避ける。
            if (st.renderHistory.passGpuMs.bucket_count() < MAX_GPU_SERIES) {
                st.renderHistory.passGpuMs.reserve(MAX_GPU_SERIES);
            }
            st.renderHistory.observedFrames.push_back(frame.applicationFrameSerial);
            while (st.renderHistory.observedFrames.size() > RenderingHistoryState::MAX_FRAMES) {
                st.renderHistory.observedFrames.pop_front();
            }
            const uint64_t oldest = st.renderHistory.observedFrames.front();
            size_t bytes = GpuHistoryBaseBytes(st);
            for (auto it = st.renderHistory.passGpuMs.begin(); it != st.renderHistory.passGpuMs.end();) {
                auto& values = it->second;
                values.erase(std::remove_if(values.begin(), values.end(), [&](const RenderingSample& sample) {
                    return sample.observedSerial < oldest;
                }), values.end());
                if (values.empty()) {
                    it = st.renderHistory.passGpuMs.erase(it);
                } else {
                    bytes += GpuSeriesBytes(it->first, values);
                    ++it;
                }
            }
            const auto& gpu = frame.rendering.gpuProfiler;
            const bool newGpuSource = !st.renderHistory.hasGpuSource || gpu.physicalFrameSerial != st.renderHistory.lastGpuPhysicalSerial ||
                                      gpu.deviceEpoch != st.renderHistory.lastGpuDeviceEpoch;
            if (!gpu.available || !newGpuSource) {
                return;
            }
            st.renderHistory.hasGpuSource = true;
            st.renderHistory.lastGpuPhysicalSerial = gpu.physicalFrameSerial;
            st.renderHistory.lastGpuDeviceEpoch = gpu.deviceEpoch;
            for (const auto& group : detail::BuildGpuPassGroups(gpu)) {
                if (!group.available || group.gpuMs > (std::numeric_limits<float>::max)()) {
                    continue;
                }
                const auto& pass = *group.source;
                // key 構築の capacity 丸めを 2 倍で先に確保し、構築後は実 capacity で系列を見積もる。
                if (pass.name.size() > GPU_HISTORY_BUDGET / 4) {
                    st.renderHistory.budgetLimited = true;
                    continue;
                }
                const size_t temporaryKeyBytes = (pass.name.size() + 288 + 1) * 2 + 64;
                if (!MakeRoomForGpuHistory(st, temporaryKeyBytes, bytes)) {
                    continue;
                }
                std::string key = detail::GpuPassSeriesKey(pass);
                const auto found = st.renderHistory.passGpuMs.find(key);
                if (found != st.renderHistory.passGpuMs.end()) {
                    auto& values = found->second;
                    const bool seen = std::any_of(values.begin(), values.end(), [&](const RenderingSample& sample) {
                        return sample.applicationSerial == pass.metadata.applicationFrameSerial && sample.physicalSerial == pass.physicalFrameSerial;
                    });
                    if (seen) {
                        continue;
                    }
                    if (values.size() == values.capacity()) {
                        values.erase(values.begin());
                    }
                    values.push_back({frame.applicationFrameSerial, pass.metadata.applicationFrameSerial, pass.physicalFrameSerial, static_cast<float>(group.gpuMs), group.intervalCount, group.measuredIntervals,
                        group.partial || !gpu.complete || gpu.droppedPassCount != 0});
                    continue;
                }
                while (st.renderHistory.passGpuMs.size() >= MAX_GPU_SERIES) {
                    RetireOldestGpuSeries(st, bytes);
                }
                const size_t reserveBytes = key.capacity() + 1 + GPU_SERIES_OVERHEAD +
                    RenderingHistoryState::MAX_FRAMES * sizeof(RenderingSample) * 2;
                if (!MakeRoomForGpuHistory(st, reserveBytes, bytes)) {
                    continue;
                }
                std::vector<RenderingSample> values;
                values.reserve(RenderingHistoryState::MAX_FRAMES);
                const size_t incomingBytes = GpuSeriesBytes(key, values);
                if (!MakeRoomForGpuHistory(st, incomingBytes, bytes)) {
                    continue;
                }
                values.push_back({frame.applicationFrameSerial, pass.metadata.applicationFrameSerial, pass.physicalFrameSerial, static_cast<float>(group.gpuMs), group.intervalCount, group.measuredIntervals,
                        group.partial || !gpu.complete || gpu.droppedPassCount != 0});
                bytes += incomingBytes;
                st.renderHistory.passGpuMs.emplace(std::move(key), std::move(values));
            }
        }, [&] {
            st.renderHistory.passGpuMs.clear();
            st.renderHistory.observedFrames.clear();
            st.renderHistory.hasGpuSource = false;
            st.renderHistory.budgetLimited = false;
        });
}

/// @brief 固定していない間に表示するフレームを決める。
void ChooseLiveFrame(ProfilerViewState& st, const std::shared_ptr<const PerformanceCapture>& previous)
{
    auto& history = st.performance;
    if (history.frozen || history.frames.empty()) {
        return;
    }
    const double nowMs = ImGui::GetTime() * 1000.0;
    const bool previousAlive = previous && std::find(history.frames.begin(), history.frames.end(), previous) != history.frames.end();
    if (previousAlive && nowMs < st.nextLiveUpdateMs) {
        history.selected = previous;
        return;
    }
    const size_t delay = (std::min)(LIVE_DELAY_FRAMES, history.frames.size() - 1);
    history.selected = history.frames[history.frames.size() - 1 - delay];
    st.nextLiveUpdateMs = nowMs + LIVE_REFRESH_MS;
}

} // namespace

bool ProfilerFilterState::Matches(const char* name, ProfilerCategoryId categoryId) const
{
    if (nameFilter[0] != '\0' && !util::StringUtils::ContainsCI(name, nameFilter)) {
        return false;
    }
    if (category && *category != categoryId) {
        return false;
    }
    return !group || detail::ClassifyProfilerGroup(name, categoryId) == group;
}

void ClearDisplayRows(ProfilerViewState& st)
{
    st.cpuRows.Clear();
    st.gpuRows.Clear();
    st.visibleProfTree = {};
    st.cpuTreeOrder.Clear();
    st.cpuFlatOrder.Clear();
    st.gpuOrder.Clear();
    st.displaySource.reset();
    st.cpuTreeRanks.clear();
    st.cpuExpanded.clear();
    st.cpuTreeStorage.Clear();
    st.cpuBaselines.clear();
    st.gpuBaselines.clear();
    st.timeline = {};
    st.filter.selectedKey.clear();
    st.filter.selectedLabel.clear();
    st.renderHistory.selectedPass.clear();
    st.renderHistory.selectedPassLabel.clear();
}

void SyncProfilerViews(ProfilerViewState& st, const ProfilerHistoryStore& store)
{
    // 帯を描くたびに立て直す印なので、ここで下ろす。画面を閉じても止まったままにならない。
    const bool hold = std::exchange(st.holdLiveFrames, false);
    if (hold && !store.Performance().frozen && !st.performance.frames.empty()) {
        return;
    }
    const auto previous = st.performance.selected;
    detail::CopyHistoryForView(store.Performance(), st.performance);
    detail::CopyHistoryForView(store.Script(), st.script);
    detail::CopyHistoryForView(store.Memory(), st.memory);
    ChooseLiveFrame(st, previous);

    // 追いかけている間も、スクリプトとメモリは CPU と同じフレームを出す。
    if (st.performance.selected && !st.script.frozen) {
        st.script.selected = detail::FrameAtOrBefore(st.script, st.performance.selected->applicationFrameSerial);
    }
    if (st.performance.selected && !st.memory.frozen) {
        st.memory.selected = detail::FrameAtOrBefore(st.memory, st.performance.selected->applicationFrameSerial);
    }

    SyncCpuView(st);
    SyncGpuView(st);
    SyncMemoryView(st);
    SyncDisplayRows(st);
}

void SyncDrawnProfilerViews(ProfilerViewState& st, const ProfilerHistoryStore& store)
{
    st.drawnSinceTick = true;
    SyncProfilerViews(st, store);
}

void ReleaseHiddenProfilerViews(ProfilerViewState& st)
{
    if (st.performance.frames.empty() && st.script.frames.empty() && st.memory.frames.empty()) {
        return;
    }

    // 写しは、収集側から退役したフレームも所有し続ける。隠れている間も持つと、履歴の予算を超えて残る。
    st.performance = {};
    st.script = {};
    st.memory = {};
    st.holdLiveFrames = false;

    // 系列は、隠れていた間のフレームを含む直近の履歴から作り直す。古い続きへ足すと、間が抜けた系列になる。
    st.profHistory = {};
    st.renderHistory.cursor = {};
}

void ClearProfilerViews(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    store.ClearPerformance();
    store.ClearScript();
    store.ClearMemory();
    st.profTree = {};
    st.profHistory = {};
    st.renderHistory = {};
    st.memHistory = {};
    st.reference = {};
    st.display.worstFrameMs = 0.0;
    st.treeSource.reset();
    ClearDisplayRows(st);
    SyncProfilerViews(st, store);
}

void SelectProfilerFrame(ProfilerViewState& st, ProfilerHistoryStore& store, std::shared_ptr<const PerformanceCapture> frame)
{
    if (!frame) {
        return;
    }
    const uint64_t serial = frame->applicationFrameSerial;
    store.Performance().selected = std::move(frame);
    store.Performance().frozen = true;
    store.Script().selected = detail::FrameAtOrBefore(st.script, serial);
    store.Script().frozen = true;
    store.Memory().selected = detail::FrameAtOrBefore(st.memory, serial);
    store.Memory().frozen = true;
    SyncProfilerViews(st, store);
}

void StepProfilerFrame(ProfilerViewState& st, ProfilerHistoryStore& store, int delta)
{
    const auto& frames = st.performance.frames;
    const auto current = std::find(frames.begin(), frames.end(), st.performance.selected);
    if (current == frames.end()) {
        return;
    }
    const auto index = std::clamp<std::ptrdiff_t>(std::distance(frames.begin(), current) + delta, 0,
        static_cast<std::ptrdiff_t>(frames.size()) - 1);
    SelectProfilerFrame(st, store, frames[static_cast<size_t>(index)]);
}

void FollowLatestFrame(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const auto follow = [](auto& history) {
        history.frozen = false;
        history.selected.reset();
        if (!history.frames.empty()) {
            history.selected = history.frames.back();
        }
    };
    follow(store.Performance());
    follow(store.Script());
    follow(store.Memory());
    st.nextLiveUpdateMs = 0.0;
    SyncProfilerViews(st, store);
}

std::vector<float> ViewFrameDurations(const ProfilerViewState& st)
{
    auto durations = detail::FrameDurationsMs(st.performance);
    // 残してある重いフレームは、次のフレームが履歴から流れた後も、捕まえたときの値を使う。
    for (size_t index = 0; index < durations.size(); ++index) {
        if (st.performance.spike && st.performance.frames[index] == st.performance.spike) {
            durations[index] = static_cast<float>(st.display.worstFrameMs);
        }
    }
    return durations;
}

double FrameBudgetMs(const EditorContext& ctx)
{
    const int targetFps = ctx.projectSettings.app.targetFps > 0 ? ctx.projectSettings.app.targetFps : 60;
    return 1000.0 / static_cast<double>(targetFps);
}

double SpikeThresholdMs(const EditorContext& ctx, const ProfilerDisplayState& display)
{
    return display.automaticSpikeThreshold ? FrameBudgetMs(ctx) * SPIKE_BUDGET_RATIO : static_cast<double>(display.spikeThresholdMs);
}

std::optional<double> CpuBaselineMs(ProfilerViewState& st, const std::string& key)
{
    if (st.reference.serial != 0) {
        const auto found = st.reference.rowMs.find(key);
        return found == st.reference.rowMs.end() ? std::nullopt : std::optional<double>(found->second);
    }
    const auto [slot, inserted] = st.cpuBaselines.try_emplace(key);
    if (inserted) {
        slot->second = detail::FiniteMedian(detail::AnalysisProfSeriesValues(st.profHistory, key));
    }
    return slot->second;
}

std::optional<double> GpuBaselineMs(ProfilerViewState& st, const std::string& seriesKey)
{
    const auto [slot, inserted] = st.gpuBaselines.try_emplace(seriesKey);
    if (!inserted) {
        return slot->second;
    }
    const auto history = st.renderHistory.passGpuMs.find(seriesKey);
    if (history != st.renderHistory.passGpuMs.end()) {
        std::vector<float> values;
        values.reserve(history->second.size());
        for (const auto& sample : history->second) {
            values.push_back(sample.ms);
        }
        slot->second = detail::FiniteMedian(std::move(values));
    }
    return slot->second;
}

void SetReferenceFrame(ProfilerViewState& st, const PerformanceCapture& frame)
{
    const auto tree = detail::BuildRecordedProfTree(frame, ClassifyRecord);
    st.reference = {};
    st.reference.serial = frame.applicationFrameSerial;
    st.reference.breakdown = detail::BreakDownMainThread(tree, frame.cpuFrameElapsedMs);
    // 階層の行は子を含む時間、まとめた行は自身の時間で比べる。履歴の系列と同じ約束に揃える。
    for (const auto& node : tree.nodes) {
        if (node.totalAvailable) {
            st.reference.rowMs[node.key] = node.totalMs;
        }
    }
    for (const auto& row : tree.flat) {
        if (row.selfAvailable) {
            st.reference.rowMs[row.key] = row.selfMs;
        }
    }
}

} // namespace fbzz::editor::profilerview

namespace fbzz::editor {

std::shared_ptr<ProfilerViewState> CreateProfilerViewState()
{
    return std::make_shared<ProfilerViewState>();
}

void RequestProfilerTab(ProfilerViewState& state, ProfilerTab tab)
{
    state.requestedTab = tab;
}

void TickProfilerWidgets(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    auto& history = store.Performance();
    const double thresholdMs = profilerview::SpikeThresholdMs(ctx, st.display);
    for (size_t index = 1; index < history.frames.size(); ++index) {
        // 所要時間は次のフレームが届いて初めて確定する。届いた側を «観測済み» として、二重に見ないようにする。
        const auto& frame = history.frames[index - 1];
        const auto& next = *history.frames[index];
        const bool observed = next.captureSessionId < st.display.lastObservedSession
            || (next.captureSessionId == st.display.lastObservedSession && next.applicationFrameSerial <= st.display.lastObservedSerial);
        if (observed) {
            continue;
        }
        st.display.lastObservedSession = next.captureSessionId;
        st.display.lastObservedSerial = next.applicationFrameSerial;
        const double durationMs = detail::FrameDurationMs(*frame, next).value_or(0.0);
        const bool heaviest = !history.spike || durationMs > st.display.worstFrameMs;
        if (st.display.catchSpikes && durationMs >= thresholdMs && heaviest) {
            history.spike = frame;
            st.display.worstFrameMs = durationMs;
        }
    }

    // 木と系列を読むのは画面だけなので、画面が出ている間は描く直前に作り、出ていなければ作らない。
    if (std::exchange(st.drawnSinceTick, false)) {
        return;
    }
    // 固定した時点の列は、収集側から流れていく前に写しておく。列が変わらなければ何も作らない。
    if (store.Performance().frozen || store.Script().frozen || store.Memory().frozen) {
        profilerview::SyncProfilerViews(st, store);
        return;
    }
    profilerview::ReleaseHiddenProfilerViews(st);
}

void ResetProfilerWidgets(ProfilerViewState& st)
{
    // スクリプトの絞り込みは個人設定として保存する値。終了時は、この後で設定を書き出すので残す。
    auto scripts = st.scripts;
    st = {};
    st.scripts = scripts;
}

} // namespace fbzz::editor
