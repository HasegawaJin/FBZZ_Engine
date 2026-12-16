/// @file    AnalysisPanel_State.cpp
/// @brief   Profiler 表示状態の生成・破棄・毎フレーム更新 (所有履歴から CPU / Memory / Rendering の派生表示行を作る)。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "AnalysisPanelInternal.hpp"

#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Profiler/AnalysisProfilerCpu.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>
#include <Profiler/ProfilerDisplayRows.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Diagnostics/Performance/FrameTimeGraph.hpp>
#include <Editor/Diagnostics/Logging/ConsoleSink.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Editor/Script/Authoring/SourceOpen.hpp>
#include <Editor/UI/Widgets/Toast.hpp>

#include <Core/Memory/MemorySystem.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>
#include <Core/Util/StringUtils.hpp>

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cmath>
#include <limits>
#include <optional>
#include <string_view>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fbzz::editor {

using namespace analysisview;

namespace {

std::string DisplayContext(const renderer::GpuProfilerViewMetadata& view, bool gpu)
{
    std::string result = std::to_string(view.sceneGeneration);
    if (gpu) result += "/" + std::to_string(view.viewId) + "/" + std::to_string(view.outputId)
        + "/" + std::to_string(view.outputGeneration);
    return result;
}

void SyncDisplayRows(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const auto& history = store.Performance();
    if (!history.selected) {
        if (!st.cpuRows.Rows().empty() || !st.gpuRows.Rows().empty()) {
            ClearDisplayRows(st);
        }
        return;
    }
    const bool modeChanged = st.displayFrozen != history.frozen;
    if (st.displaySource.lock() == history.selected && !modeChanged) {
        return;
    }
    st.displaySource = history.selected;
    st.displayFrozen = history.frozen;
    const auto& frame = *history.selected;
    std::vector<std::string> parents(st.profTree.nodes.size());
    for (const auto& node : st.profTree.nodes)
        for (const int child : node.children) {
            parents[static_cast<size_t>(child)] = node.key;
        }
    std::vector<CpuDisplayRow> rows;
    rows.reserve(st.profTree.nodes.size() + st.profTree.flat.size());
    for (size_t i = 0; i < st.profTree.nodes.size(); ++i) {
        const auto& node = st.profTree.nodes[i];
        rows.push_back({node.key, node.name, node.category.name, parents[i], node.category.color,
            node.totalMs, node.selfMs, node.calls, node.depth, node.totalAvailable, node.selfAvailable, false});
    }
    for (const auto& row : st.profTree.flat)
        rows.push_back({row.key, row.name, row.category.name, {}, row.category.color, row.totalMs, row.selfMs,
            row.calls, 0, row.totalAvailable, row.selfAvailable, true});
    const uint64_t generation = st.cpuRows.Generation();
    const auto& filter = frame.captureFilter;
    const std::string cpuContext = DisplayContext(frame.rendering.gpuCurrentView, false)
        + "/" + std::to_string(filter.category.size()) + ":" + filter.category
        + "/" + std::to_string(filter.scope.size()) + ":" + filter.scope;
    st.cpuRows.Update(frame.captureSessionId, frame.applicationFrameSerial, cpuContext, history.frozen, rows);
    if (generation != st.cpuRows.Generation()) {
        st.profilerFilter.selectedKey.clear();
        st.cpuTreeOrder.Clear();
        st.cpuFlatOrder.Clear();
        st.cpuExpanded.clear();
    }
    st.visibleProfTree = {};
    st.visibleProfTree.frameMs = st.profTree.frameMs;
    std::unordered_map<std::string_view, int> indices;
    for (const auto& entry : st.cpuRows.Rows()) {
        const auto& row = entry.value;
        if (row.flat) {
            AnalysisProfFlatRow item;
            item.name = row.name.c_str();
            item.category = {row.category.c_str(), row.color};
            item.key = row.key;
            item.totalMs = row.totalMs;
            item.selfMs = row.selfMs;
            item.calls = row.calls;
            item.totalAvailable = entry.present && row.totalAvailable;
            item.selfAvailable = entry.present && row.selfAvailable;
            st.visibleProfTree.flat.push_back(std::move(item));
        } else {
            AnalysisProfNode item;
            item.name = row.name.c_str();
            item.category = {row.category.c_str(), row.color};
            item.key = row.key;
            item.totalMs = row.totalMs;
            item.selfMs = row.selfMs;
            item.calls = row.calls;
            item.depth = row.depth;
            item.totalAvailable = entry.present && row.totalAvailable;
            item.selfAvailable = entry.present && row.selfAvailable;
            indices.emplace(row.key, static_cast<int>(st.visibleProfTree.nodes.size()));
            st.visibleProfTree.nodes.push_back(std::move(item));
        }
    }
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
    for (auto item = st.cpuExpanded.begin(); item != st.cpuExpanded.end();) {
        if (!indices.contains(item->first)) {
            item = st.cpuExpanded.erase(item);
        } else {
            ++item;
        }
    }
    const auto& gpu = frame.rendering.gpuProfiler;
    const bool sourceChanged = !st.displayHasGpuSource || st.displayGpuEpoch != gpu.deviceEpoch || st.displayGpuPhysical != gpu.physicalFrameSerial;
    const bool newSource = gpu.supported && gpu.available && sourceChanged;
    const uint64_t gpuGeneration = st.gpuRows.Generation();
    const std::string gpuContext = DisplayContext(frame.rendering.gpuCurrentView, true) + "/device/"
        + std::to_string(gpu.available ? gpu.deviceEpoch : st.displayGpuEpoch);
    const bool contextChanged = st.displayGpuContext != gpuContext || st.gpuRows.Serial() > frame.applicationFrameSerial || modeChanged;
    st.gpuRows.Update(frame.captureSessionId, frame.applicationFrameSerial, gpuContext, history.frozen,
        newSource || contextChanged || history.frozen ? detail::BuildGpuDisplayRows(gpu) : std::vector<detail::GpuDisplayRow>{});
    if (gpuGeneration != st.gpuRows.Generation()) {
        st.renderHistory.selectedPass.clear();
        st.gpuOrder.Clear();
    }
    st.displayGpuContext = gpuContext;
    if (newSource) {
        st.displayHasGpuSource = true;
        st.displayGpuPhysical = gpu.physicalFrameSerial;
        st.displayGpuEpoch = gpu.deviceEpoch;
    }
    std::vector<CpuDisplayRow> cpuPasses;
    for (const auto& [name, ms] : frame.rendering.passTimings) {
        cpuPasses.push_back({name, name, {}, {}, 0, ms, 0.0, 0, 0, std::isfinite(ms) && ms >= 0.0, false, true});
    }
    st.cpuPassRows.Update(frame.captureSessionId, frame.applicationFrameSerial,
        DisplayContext(frame.rendering.gpuCurrentView, true), history.frozen, cpuPasses);
}

/// @brief 文字列にキーワードが含まれるか調べる。
/// @note 計測マーカーに明示カテゴリがない場合、既存の関数名から大枠カテゴリを推定するのに使う。
bool ContainsKeyword(const char* text, const char* keyword)
{
    return text != nullptr && keyword != nullptr && std::strstr(text, keyword) != nullptr;
}

/// @brief ProfileRecord を Unity Profiler 風の大分類へ割り当てる。
/// @note FBZZ_PROFILE_SCOPE 呼び出し側にカテゴリ引数を増やすより、Editor 表示側で分類ルールを持つ方が調整しやすい。
ProfilerCategory ClassifyProfileRecord(const profiler::ProfileRecord& record)
{
    const char* name = record.name;
    const char* category = record.category;

    if (ContainsKeyword(name, "Render") || ContainsKeyword(name, "Renderer") ||
        ContainsKeyword(name, "Graph") || ContainsKeyword(name, "Shadow") ||
        ContainsKeyword(name, "GBuffer") || ContainsKeyword(name, "Deferred") ||
        ContainsKeyword(name, "Forward") || ContainsKeyword(name, "Bloom") ||
        ContainsKeyword(name, "FXAA") || ContainsKeyword(name, "SSAO") ||
        ContainsKeyword(name, "Sky") || ContainsKeyword(name, "Terrain") ||
        ContainsKeyword(category, "Rendering")) {
        return { "Rendering", IM_COL32(82, 145, 255, 225) };
    }

    if (ContainsKeyword(name, "Script") || ContainsKeyword(name, "OnUpdate") ||
        ContainsKeyword(name, "Invoke") || ContainsKeyword(category, "Scripts")) {
        return { "Scripts", IM_COL32(76, 211, 194, 225) };
    }

    if (ContainsKeyword(name, "Physics") || ContainsKeyword(name, "physics::") ||
        ContainsKeyword(name, "Collider") || ContainsKeyword(name, "Collision") ||
        ContainsKeyword(name, "Constraint") || ContainsKeyword(category, "Physics")) {
        return { "Physics", IM_COL32(242, 151, 76, 225) };
    }

    if (ContainsKeyword(name, "Animator") || ContainsKeyword(name, "Animation") ||
        ContainsKeyword(name, "IKSystem") || ContainsKeyword(name, "Skeleton") ||
        ContainsKeyword(category, "Animation")) {
        return { "Animation", IM_COL32(106, 190, 96, 225) };
    }

    if (ContainsKeyword(name, "UISystem") || ContainsKeyword(name, "UI::") ||
        ContainsKeyword(name, "ImGui") || ContainsKeyword(category, "UI")) {
        return { "UI", IM_COL32(177, 118, 224, 225) };
    }

    if (ContainsKeyword(name, "Editor") || ContainsKeyword(name, "Viewport") ||
        ContainsKeyword(name, "Inspector") || ContainsKeyword(name, "Asset") ||
        ContainsKeyword(name, "Console") || ContainsKeyword(category, "Editor")) {
        return { "Editor", IM_COL32(226, 196, 86, 225) };
    }

    if (ContainsKeyword(name, "Input") || ContainsKeyword(name, "Window::PollEvents") ||
        ContainsKeyword(category, "Input")) {
        return { "Input", IM_COL32(232, 95, 95, 225) };
    }

    if (ContainsKeyword(name, "Memory") || ContainsKeyword(name, "ResourceManager") ||
        ContainsKeyword(category, "Memory")) {
        return { "Memory", IM_COL32(213, 94, 160, 225) };
    }

    if (ContainsKeyword(name, "Scene") || ContainsKeyword(name, "TransformSystem") ||
        ContainsKeyword(category, "Scene")) {
        return { "Scene", IM_COL32(128, 176, 119, 225) };
    }

    if (ContainsKeyword(name, "Audio") || ContainsKeyword(category, "Audio")) {
        return { "Audio", IM_COL32(217, 126, 170, 225) };
    }

    return { "Others", IM_COL32(140, 140, 140, 225) };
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

} // namespace

namespace analysisview {

void ClearDisplayRows(ProfilerViewState& st)
{
    st.cpuRows.Clear();
    st.cpuPassRows.Clear();
    st.gpuRows.Clear();
    st.visibleProfTree = {};
    st.cpuTreeOrder.Clear();
    st.cpuFlatOrder.Clear();
    st.gpuOrder.Clear();
    st.displayHasGpuSource = false;
    st.displaySource.reset();
    st.displayGpuContext.clear();
    st.cpuTreeRanks.clear();
    st.cpuExpanded.clear();
    st.cpuTreeStorage.Clear();
    st.profilerFilter.selectedKey.clear();
    st.profilerFilter.selectedLabel.clear();
    st.renderHistory.selectedPass.clear();
    st.renderHistory.selectedPassLabel.clear();
}

void SyncPerformanceView(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const auto& history = store.Performance();
    if (!history.selected || st.treeSource.lock() != history.selected) {
        st.profTree = {};
        if (history.selected) {
            st.profTree = BuildRecordedProfTree(*history.selected, ClassifyProfileRecord);
        }
        st.treeSource = history.selected;
    }
    const size_t limit = static_cast<size_t>((std::max)(1, st.profilerDisplay.historyFrameLimit));
    const bool changed = ProjectSelectedHistory(history, st.profHistory.cursor, limit,
        [&](const PerformanceCapture& frame) {
            if (history.selected.get() == &frame) {
                detail::PushAnalysisProfHistory(st.profHistory, st.profTree, frame.cpuFrameElapsedMs, limit);
            } else {
                detail::PushAnalysisProfHistory(st.profHistory, BuildRecordedProfTree(frame, ClassifyProfileRecord), frame.cpuFrameElapsedMs, limit);
            }
        }, [&] {
            st.profHistory.frames.clear();
            st.profHistory.frameMs.clear();
            st.profHistory.elapsedMs.clear();
            st.profHistory.unavailableKeys.clear();
            st.profHistory.completeFrames.clear();
            st.profHistory.stats.clear();
            st.profHistory.completeFrameCount = 0;
            st.profHistory.retainedBytes = 0;
            st.profHistory.budgetLimited = false;
        });
    if (changed) {
        detail::UpdateAnalysisProfStats(st.profHistory);
    }
    SyncDisplayRows(st, store);
}

void SyncMemoryView(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    ProjectSelectedHistory(store.Memory(), st.memHistory.cursor, MemoryHistoryState::kMaxFrames, [&](const MemoryProfileSnapshot& frame) {
            for (const auto& tag : frame.tags) {
                auto& values = st.memHistory.tagUsedMB[tag.name];
                values.push_back(static_cast<float>(tag.stats.used) / (1024.0f * 1024.0f));
                while (values.size() > MemoryHistoryState::kMaxFrames) {
                    values.pop_front();
                }
            } }, [&] { st.memHistory.tagUsedMB.clear(); st.memHistory.autoFit = true; });
}

void SyncRenderingView(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    ProjectSelectedHistory(store.Performance(), st.renderHistory.cursor, RenderingHistoryState::kMaxFrames,
        [&](const PerformanceCapture& frame) {
            // 最大系列数を先に予約し、sample 挿入時の bucket 再確保による一時増幅を避ける。
            if (st.renderHistory.passGpuMs.bucket_count() < MAX_GPU_SERIES) {
                st.renderHistory.passGpuMs.reserve(MAX_GPU_SERIES);
            }
            st.renderHistory.observedFrames.push_back(frame.applicationFrameSerial);
            while (st.renderHistory.observedFrames.size() > RenderingHistoryState::kMaxFrames) {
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
                    RenderingHistoryState::kMaxFrames * sizeof(RenderingSample) * 2;
                if (!MakeRoomForGpuHistory(st, reserveBytes, bytes)) {
                    continue;
                }
                std::vector<RenderingSample> values;
                values.reserve(RenderingHistoryState::kMaxFrames);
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

} // namespace analysisview

std::shared_ptr<ProfilerViewState> CreateProfilerViewState()
{
    return std::make_shared<ProfilerViewState>();
}

void TickProfilerWidgets(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    auto& history = store.Performance();
    for (const auto& frame : history.frames) {
        if (frame->captureSessionId < st.profilerDisplay.lastObservedSession ||
            (frame->captureSessionId == st.profilerDisplay.lastObservedSession && frame->applicationFrameSerial <= st.profilerDisplay.lastObservedSerial)) {
            continue;
        }
        st.profilerDisplay.lastObservedSession = frame->captureSessionId;
        st.profilerDisplay.lastObservedSerial = frame->applicationFrameSerial;
        if (st.profilerDisplay.catchSpikes && frame->wallFrameIntervalAvailable && frame->wallFrameIntervalMs >= st.profilerDisplay.spikeThresholdMs &&
            (!history.spike || frame->wallFrameIntervalMs > history.spike->wallFrameIntervalMs)) {
            history.spike = frame;
        }
    }
    SyncPerformanceView(st, store);
    SyncMemoryView(st, store);
    SyncRenderingView(st, store);
}

void ResetProfilerWidgets(ProfilerViewState& st)
{
    st.profilerDisplay = {};
    st.profilerFilter = {};
    st.profTree = {};
    st.profHistory = {};
    st.memHistory = {};
    st.renderHistory = {};
    st.treeSource.reset();
    st.renderPlanText.clear();
    ClearDisplayRows(st);
}

} // namespace fbzz::editor
