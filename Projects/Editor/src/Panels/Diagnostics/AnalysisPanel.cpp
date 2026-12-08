/// @file    AnalysisPanel.cpp
/// @brief   Profiler と MemoryDebug を ImGui で表示する診断パネル実装。
/// @author  Hasegawa Jin
/// @date    2026-06-02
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
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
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

namespace detail {
namespace {
/// @see https://github.com/aappleby/smhasher/blob/master/src/MurmurHash3.cpp MurmurHash3 x64 128 finalization。
uint64_t MixProfilePathWord(uint64_t value)
{
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ULL;
    return value ^ (value >> 33);
}
/// @note 非暗号識別子。異なる意味の衝突を検出したframeは不完全とする。
/// @see https://github.com/aappleby/smhasher/blob/master/src/MurmurHash3.cpp MurmurHash3 x64 128 bodyと8 byte tail。
ProfilePathId ExtendProfilePath(ProfilePathId parent, uint64_t word)
{
    const auto rotate = [](uint64_t value, unsigned amount) { return (value << amount) | (value >> (64 - amount)); };
    constexpr uint64_t FIRST = 0x87c37b91114253d5ULL;
    constexpr uint64_t SECOND = 0x4cf5ad432745937fULL;
    uint64_t low = 0;
    uint64_t high = 0;
    uint64_t first = rotate(parent.low * FIRST, 31) * SECOND;
    low ^= first;
    low = rotate(low, 27);
    low += high;
    low = low * 5 + 0x52dce729;
    uint64_t second = rotate(parent.high * SECOND, 33) * FIRST;
    high ^= second;
    high = rotate(high, 31);
    high += low;
    high = high * 5 + 0x38495ab5;
    first = rotate(word * FIRST, 31) * SECOND;
    low ^= first;
    low ^= 24;
    high ^= 24;
    low += high;
    high += low;
    low = MixProfilePathWord(low);
    high = MixProfilePathWord(high);
    low += high;
    high += low;
    return {low, high};
}
ProfilePathId DescriptorPath(const profiler::PerformanceDescriptor& descriptor)
{
    return ExtendProfilePath({std::hash<std::string_view>{}(descriptor.name),
        std::hash<std::string_view>{}(descriptor.category)}, descriptor.color);
}
std::string ProfilePathKey(ProfilePathId path)
{
    char key[33];
    std::snprintf(key, sizeof(key), "%016llx%016llx", static_cast<unsigned long long>(path.low),
        static_cast<unsigned long long>(path.high));
    return key;
}
bool SameDescriptor(const profiler::PerformanceDescriptor& first, const profiler::PerformanceDescriptor& second)
{
    return first.name == second.name && first.category == second.category && first.color == second.color;
}
struct PathHash {
    size_t operator()(ProfilePathId path) const { return static_cast<size_t>(MixProfilePathWord(path.low ^ path.high)); }
};
struct NodeKey {
    size_t parent = 0; ///< 親ノードの添字。
    ProfilePathId descriptor; ///< ノードの計測スコープ識別子。
    bool operator==(const NodeKey&) const = default;
};
struct NodeHash {
    size_t operator()(const NodeKey& key) const { return PathHash{}(key.descriptor) ^ key.parent; }
};
void MarkTreeIncomplete(AnalysisProfTree& tree, const char* reason)
{
    tree.complete = false;
    if (!tree.unavailableReason) {
        tree.unavailableReason = reason;
    }
}
void RetireAnalysisProfFrame(AnalysisProfHistory& history)
{
    const auto retired = std::move(history.frames.front());
    const auto unavailable = std::move(history.unavailableKeys.front());
    history.frames.pop_front();
    history.unavailableKeys.pop_front();
    history.frameMs.pop_front();
    if (history.completeFrames.front()) {
        --history.completeFrameCount;
    }
    history.completeFrames.pop_front();
    for (const auto& [key, value] : retired) {
        history.retainedBytes -= key.capacity() * 2 + sizeof(key) * 2 + sizeof(AnalysisProfHistory::Stat) + 128;
        const auto found = history.stats.find(key);
        if (found == history.stats.end()) {
            continue;
        }
        auto& stat = found->second;
        stat.total -= value;
        if (--stat.occurrences == 0) {
            history.stats.erase(found);
            continue;
        }
        if (stat.peak == static_cast<double>(value)) {
            const bool peakStillLatest = !history.frames.empty() && history.frames.back().contains(key) &&
                history.frames.back().at(key) >= value;
            if (!peakStillLatest) {
                stat.peak = 0.0;
                for (const auto& frame : history.frames)
                    if (const auto item = frame.find(key); item != frame.end()) {
                        stat.peak = (std::max)(stat.peak, static_cast<double>(item->second));
                    }
            }
        }
    }
    for (const auto& key : unavailable) {
        history.retainedBytes -= key.capacity() * 2 + sizeof(key) * 2 + sizeof(AnalysisProfHistory::Stat) + 128;
        const auto found = history.stats.find(key);
        if (found == history.stats.end()) {
            continue;
        }
        --found->second.unavailableCount;
        if (--found->second.occurrences == 0) {
            history.stats.erase(found);
        }
    }
}
} // namespace

AnalysisProfTree BuildRecordedProfTree(const profiler::PerformanceSnapshot& snapshot,
    ProfilerCategory (*classify)(const profiler::ProfileRecord&))
{
    AnalysisProfTree tree;
    tree.frameMs = snapshot.scopeRootSumMs;
    tree.complete = snapshot.complete && snapshot.droppedSampleCount == 0;
    tree.frameTotalAvailable = snapshot.available && snapshot.complete && snapshot.droppedSampleCount == 0 &&
        snapshot.faultedSampleCount == 0 && snapshot.abortedSampleCount == 0 &&
        std::isfinite(snapshot.scopeRootSumMs) && snapshot.scopeRootSumMs >= 0.0;
    constexpr size_t TREE_BUDGET = 4 * 1024 * 1024;
    constexpr size_t DESCRIPTOR_BYTES = 128;
    constexpr size_t SAMPLE_INDEX_BYTES = 96;
    constexpr size_t NODE_BYTES = sizeof(AnalysisProfNode) * 2 + 64 + 96 * 2 + 64;
    constexpr size_t FLAT_BYTES = sizeof(AnalysisProfFlatRow) * 2 + 64 + 96;
    if (snapshot.descriptors.size() > TREE_BUDGET / DESCRIPTOR_BYTES ||
        snapshot.samples.size() > (TREE_BUDGET - snapshot.descriptors.size() * DESCRIPTOR_BYTES) / SAMPLE_INDEX_BYTES) {
        MarkTreeIncomplete(tree, "Derived scope tree unavailable: bounded input indices exceeded their budget.");
        return tree;
    }
    size_t bytes = snapshot.descriptors.size() * DESCRIPTOR_BYTES + snapshot.samples.size() * SAMPLE_INDEX_BYTES;
    const size_t initial = (std::min)(size_t{64}, snapshot.samples.size());
    tree.nodes.reserve(initial);
    tree.flat.reserve(initial);
    tree.roots.reserve(initial);
    bytes += initial * (sizeof(AnalysisProfNode) + sizeof(AnalysisProfFlatRow) + sizeof(int));
    struct DescriptorSlot {
        const profiler::PerformanceDescriptor* descriptor = nullptr; ///< スロットが指す計測スコープの記述。
        ProfilePathId path; ///< 計測スコープの階層パス ID。
    };
    std::unordered_map<uint64_t, DescriptorSlot> descriptors;
    descriptors.reserve(snapshot.descriptors.size());
    for (const auto& descriptor : snapshot.descriptors) {
        const auto [slot, inserted] = descriptors.emplace(descriptor.sampleKey, DescriptorSlot{&descriptor, DescriptorPath(descriptor)});
        if (!inserted && !SameDescriptor(*slot->second.descriptor, descriptor)) {
            MarkTreeIncomplete(tree, "Derived scope tree partial: conflicting descriptor identities.");
        }
    }
    struct RowSlot {
        size_t index = 0; ///< スロットが指す行の添字。
        const profiler::PerformanceDescriptor* descriptor = nullptr; ///< 行が指す計測スコープの記述。
    };
    std::unordered_map<uint64_t, size_t> sampleNodes;
    std::unordered_map<NodeKey, RowSlot, NodeHash> nodes;
    std::unordered_map<ProfilePathId, NodeKey, PathHash> paths;
    std::unordered_map<ProfilePathId, RowSlot, PathHash> flat;
    const size_t missingParent = snapshot.samples.size();
    const uint64_t firstSampleId = snapshot.samples.empty() ? 0 : snapshot.samples.front().sampleId;
    bool contiguousSampleIds = firstSampleId != 0;
    for (size_t index = 0; contiguousSampleIds && index < snapshot.samples.size(); ++index) {
        const uint64_t id = snapshot.samples[index].sampleId;
        contiguousSampleIds = id >= firstSampleId && id - firstSampleId == index;
    }
    // Validate IDs before indexing; malformed or sparse captures retain the legacy overwrite and missing-parent rules.
    // The existing per-sample budget also bounds this smaller array; skipped samples never publish a parent mapping.
    std::vector<size_t> contiguousSampleNodes;
    if (contiguousSampleIds) {
        contiguousSampleNodes.assign(snapshot.samples.size(), missingParent);
    } else {
        sampleNodes.reserve(snapshot.samples.size());
    }
    for (const auto& sample : snapshot.samples) {
        const auto found = descriptors.find(sample.sampleKey);
        if (found == descriptors.end()) {
            MarkTreeIncomplete(tree, "Derived scope tree partial: a scope descriptor is missing.");
            continue;
        }
        const auto& descriptor = *found->second.descriptor;
        size_t parentIndex = missingParent;
        if (sample.parentSampleId != 0) {
            if (contiguousSampleIds) {
                if (sample.parentSampleId >= firstSampleId
                    && sample.parentSampleId - firstSampleId < contiguousSampleNodes.size()) {
                    parentIndex = contiguousSampleNodes[static_cast<size_t>(sample.parentSampleId - firstSampleId)];
                }
            } else if (const auto parent = sampleNodes.find(sample.parentSampleId); parent != sampleNodes.end()) {
                parentIndex = parent->second;
            }
        }
        const bool hasParent = parentIndex != missingParent;
        if (sample.parentSampleId != 0 && !hasParent) {
            MarkTreeIncomplete(tree, "Derived scope tree partial: a scope parent is missing.");
            continue;
        }
        const NodeKey nodeKey{parentIndex, found->second.path};
        auto node = nodes.find(nodeKey);
        auto row = flat.find(found->second.path);
        if ((node != nodes.end() && !SameDescriptor(*node->second.descriptor, descriptor)) ||
            (row != flat.end() && !SameDescriptor(*row->second.descriptor, descriptor))) {
            MarkTreeIncomplete(tree, "Derived scope tree partial: a semantic scope identity collision.");
            continue;
        }
        const bool newNode = node == nodes.end();
        const bool newFlat = row == flat.end();
        const size_t incoming = (newNode ? NODE_BYTES : 0) + (newFlat ? FLAT_BYTES : 0);
        if (incoming > TREE_BUDGET - (std::min)(bytes, TREE_BUDGET)) {
            MarkTreeIncomplete(tree, "Derived scope tree partial: bounded aggregation budget reached.");
            if (!newFlat) {
                tree.flat[row->second.index].totalAvailable = false;
                tree.flat[row->second.index].selfAvailable = false;
            }
            continue;
        }
        if (newNode) {
            const auto parentPath = hasParent ? tree.nodes[parentIndex].pathId : ProfilePathId{};
            const auto path = ExtendProfilePath(ExtendProfilePath(parentPath, nodeKey.descriptor.low), nodeKey.descriptor.high);
            const auto [pathSlot, inserted] = paths.emplace(path, nodeKey);
            if (!inserted && pathSlot->second != nodeKey) {
                MarkTreeIncomplete(tree, "Derived scope tree partial: a parent path identity collision.");
                continue;
            }
            AnalysisProfNode item;
            item.name = descriptor.name.c_str();
            item.pathId = path;
            item.key = ProfilePathKey(path);
            item.depth = hasParent ? tree.nodes[parentIndex].depth + 1 : 0;
            profiler::ProfileRecord record;
            record.name = item.name;
            record.category = descriptor.category.c_str();
            record.color = descriptor.color;
            item.category = classify ? classify(record) : ProfilerCategory{record.category, record.color};
            const size_t index = tree.nodes.size();
            tree.nodes.push_back(std::move(item));
            node = nodes.emplace(nodeKey, RowSlot{index, &descriptor}).first;
            if (hasParent) {
                tree.nodes[parentIndex].children.push_back(static_cast<int>(index));
            } else {
                tree.roots.push_back(static_cast<int>(index));
            }
        }
        if (newFlat) {
            AnalysisProfFlatRow item;
            item.name = descriptor.name.c_str();
            item.category = tree.nodes[node->second.index].category;
            item.key = std::string("\x1f") + ProfilePathKey(nodeKey.descriptor);
            const size_t index = tree.flat.size();
            tree.flat.push_back(std::move(item));
            row = flat.emplace(nodeKey.descriptor, RowSlot{index, &descriptor}).first;
        }
        bytes += incoming;
        if (contiguousSampleIds) {
            contiguousSampleNodes[static_cast<size_t>(sample.sampleId - firstSampleId)] = node->second.index;
        } else {
            sampleNodes[sample.sampleId] = node->second.index;
        }
        const bool totalAvailable = sample.status == profiler::ProfileSampleStatus::COMPLETE &&
            std::isfinite(sample.inclusiveMs) && sample.inclusiveMs >= 0.0;
        const bool selfAvailable = totalAvailable && sample.selfAvailable &&
            sample.sampleKind != profiler::ProfileSampleKind::EXTERNAL_DURATION &&
            std::isfinite(sample.selfMs) && sample.selfMs >= 0.0;
        if (!totalAvailable) {
            tree.frameTotalAvailable = false;
            MarkTreeIncomplete(tree, "Derived scope tree partial: an interval is unfinished or invalid.");
        }
        auto& item = tree.nodes[node->second.index];
        auto& flatItem = tree.flat[row->second.index];
        if (totalAvailable) {
            item.totalMs += sample.inclusiveMs;
            flatItem.totalMs += sample.inclusiveMs;
        }
        if (selfAvailable) {
            item.selfMs += sample.selfMs;
            flatItem.selfMs += sample.selfMs;
        }
        item.totalAvailable &= totalAvailable;
        flatItem.totalAvailable &= totalAvailable;
        item.selfAvailable &= selfAvailable;
        flatItem.selfAvailable &= selfAvailable;
        ++item.calls;
        ++flatItem.calls;
    }
    return tree;
}

void UpdateAnalysisProfStats(AnalysisProfHistory& history)
{
    const double count = static_cast<double>((std::max)(size_t{1}, history.completeFrameCount));
    for (auto& [key, stat] : history.stats) {
        (void)key;
        stat.avg = stat.total / count;
        stat.available = stat.unavailableCount == 0 && history.completeFrameCount != 0;
    }
}
void PushAnalysisProfHistory(AnalysisProfHistory& history, const AnalysisProfTree& tree, double elapsedMs, size_t limit)
{
    limit = (std::max)(size_t{1}, limit);
    history.elapsedMs.push_back(static_cast<float>(elapsedMs));
    while (history.elapsedMs.size() > limit) {
        history.elapsedMs.pop_front();
    }
    constexpr size_t ENTRY_BYTES = 64 * 2 + sizeof(std::string) * 2 + sizeof(AnalysisProfHistory::Stat) + 128;
    const size_t incomingBytes = (tree.nodes.size() + tree.flat.size()) * ENTRY_BYTES;
    while (!history.frames.empty() && history.retainedBytes + incomingBytes > 4 * 1024 * 1024) {
        history.budgetLimited = true;
        RetireAnalysisProfFrame(history);
    }
    std::unordered_map<std::string, float> frame;
    std::unordered_set<std::string> unavailable;
    const bool complete = tree.complete && incomingBytes <= 4 * 1024 * 1024;
    if (complete) {
        ++history.completeFrameCount;
        frame.reserve(tree.nodes.size() + tree.flat.size());
        for (const auto& node : tree.nodes) {
            if (node.totalAvailable) {
                frame[node.key] += static_cast<float>(node.totalMs);
            } else {
                unavailable.insert(node.key);
            }
        }
        for (const auto& row : tree.flat) {
            if (row.selfAvailable) {
                frame[row.key] = static_cast<float>(row.selfMs);
            } else {
                unavailable.insert(row.key);
            }
        }
    }
    for (const auto& [key, value] : frame) {
        history.retainedBytes += key.capacity() * 2 + sizeof(key) * 2 + sizeof(AnalysisProfHistory::Stat) + 128;
        auto& stat = history.stats[key];
        stat.total += value;
        stat.peak = (std::max)(stat.peak, static_cast<double>(value));
        ++stat.occurrences;
    }
    for (const auto& key : unavailable) {
        history.retainedBytes += key.capacity() * 2 + sizeof(key) * 2 + sizeof(AnalysisProfHistory::Stat) + 128;
        auto& stat = history.stats[key];
        ++stat.unavailableCount;
        ++stat.occurrences;
    }
    history.frames.push_back(std::move(frame));
    history.unavailableKeys.push_back(std::move(unavailable));
    history.frameMs.push_back(tree.frameTotalAvailable ? static_cast<float>(tree.frameMs) : (std::numeric_limits<float>::quiet_NaN)());
    history.completeFrames.push_back(complete);
    if (incomingBytes > 4 * 1024 * 1024) {
        history.budgetLimited = true;
    }
    while (history.frames.size() > limit || history.retainedBytes > 4 * 1024 * 1024) {
        RetireAnalysisProfFrame(history);
    }
}
std::vector<float> AnalysisProfSeriesValues(const AnalysisProfHistory& history, const std::string& key)
{
    const float missing = (std::numeric_limits<float>::quiet_NaN)();
    const bool known = key.empty() || history.stats.contains(key);
    std::vector<float> values;
    values.reserve(history.frames.size());
    for (size_t index = 0; index < history.frames.size(); ++index) {
        if (key.empty()) {
            values.push_back(history.frameMs[index]);
            continue;
        }
        if (!known || !history.completeFrames[index] || history.unavailableKeys[index].contains(key)) {
            values.push_back(missing);
            continue;
        }
        const auto item = history.frames[index].find(key);
        values.push_back(item == history.frames[index].end() ? 0.0f : item->second);
    }
    return values;
}
} // namespace detail

namespace {

using detail::ProfilerCategory;
using detail::DerivedHistoryCursor;
using detail::AnalysisProfNode;
using detail::AnalysisProfFlatRow;
using detail::AnalysisProfTree;
using detail::AnalysisProfHistory;
using detail::BuildRecordedProfTree;
using detail::ProjectSelectedHistory;

/// @note 表示範囲とスパイク判定の cursor のみ保持し、計測値は所有履歴から読む。
struct ProfilerDisplayState {
    uint64_t lastObservedSession = 0; ///< 最後に観測した capture session ID。
    uint64_t lastObservedSerial = 0; ///< 最後に観測したフレーム通し番号。
    int historyFrameLimit = 60; ///< 保持する履歴のフレーム数。

    /// @note Freeze や表示更新とは独立して確定フレームのスパイクを検出する。
    bool     catchSpikes = true; ///< true ならしきい値を超えたフレームをスパイクとして固定する。
    float    spikeThresholdMs = 20.0f; ///< スパイクとみなすフレーム時間 [ms]。
};


struct ProfilerFilterState {
    char        nameFilter[128] = {}; ///< 名前による絞り込み文字列。
    int         categoryFilterIndex = 0; ///< カテゴリー絞り込みの選択添字。0 は絞り込みなし。
    float       minMsFilter = 0.0f; ///< この時間 [ms] 未満の行を隠すしきい値。
    bool        flatView = false; ///< true なら階層を畳んで平らな一覧にする。
    std::string selectedKey; ///< 選択中の行のキー。
    std::string selectedLabel; ///< 選択中の行の表示名。
};

const char* const k_profilerCategoryNames[] = {
    "All", "Rendering", "Scripts", "Physics", "Animation",
    "UI", "Editor", "Input", "Memory", "Scene", "Audio", "Others"
};
constexpr int k_profilerCategoryCount = 12;

struct MemoryFilterState {
    char tagFilter[64] = {}; ///< メモリタグの絞り込み文字列。
};

struct RenderingFilterState {
    char passFilter[64] = {}; ///< パス名の絞り込み文字列。
};


struct MemoryHistoryState {
    static constexpr std::size_t kMaxFrames = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::deque<float>> tagUsedMB; ///< タグごとの使用量 [MB] の履歴。
    std::string selectedTag; ///< グラフで選択中のタグ。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    bool autoFit = true; ///< true ならグラフの範囲を自動調整する。
    std::optional<ImPlotRect> limits; ///< 手動で設定したグラフの範囲。
    bool applyLimits = false; ///< 次フレームで limits をグラフへ適用するなら true。
};

using RenderingSample = detail::GpuHistoryDisplaySample;

struct RenderingHistoryState {
    static constexpr std::size_t kMaxFrames = 128; ///< 保持するフレーム数の上限。
    std::unordered_map<std::string, std::vector<RenderingSample>> passGpuMs; ///< パスごとの GPU 時間の履歴。
    std::deque<uint64_t> observedFrames; ///< 観測したフレームの通し番号。
    uint64_t lastGpuPhysicalSerial = 0; ///< 最後に取り込んだ GPU 計測の通し番号。
    uint64_t lastGpuDeviceEpoch = 0; ///< 最後に取り込んだ GPU 計測のデバイス世代。
    bool hasGpuSource = false; ///< GPU 計測の取得元があるなら true。
    bool budgetLimited = false; ///< 履歴の予算のため取り込みを制限しているなら true。
    DerivedHistoryCursor cursor; ///< 履歴の読み取り位置。
    std::string selectedPass; ///< グラフで選択中のパスのキー。
    std::string selectedPassLabel; ///< グラフで選択中のパスの表示名。
    bool autoFit = true; ///< true ならグラフの範囲を自動調整する。
};

struct CpuDisplayRow {
    std::string key, name, category, parentKey; ///< 行の識別キー。
    uint32_t color = 0; ///< 行の表示色。
    double totalMs = 0.0, selfMs = 0.0; ///< 合計時間 [ms]。
    int calls = 0, depth = 0; ///< 呼び出し回数。
    bool totalAvailable = false, selfAvailable = false, flat = false; ///< totalMs が有効なら true。
    [[nodiscard]] size_t DynamicBytes() const { return key.capacity() + name.capacity() + category.capacity() + parentKey.capacity() + 4; }
};

/// @note 生存リソースの集計は台帳を全走査するため、表示用に保持して毎フレームは回さない。
struct LiveResourceState {
    std::vector<MemoryLeakGroup> groups; ///< リソースの種別ごとの集計。
    float       elapsed   = 0.0f; ///< 最後の収集からの経過時間 [秒]。
    bool        collected = false; ///< 収集済みなら true。
    std::size_t liveCount = 0; ///< 生存しているリソースの数。
    std::size_t liveBytes = 0; ///< 生存しているリソースの合計バイト数。
};

/// @note リーク差分の比較は台帳を全走査するため、表示用に保持して毎フレームは回さない。
struct LeakDiffState {
    MemoryLeakReport live; ///< 現在生存しているリソースの報告。
    MemoryLeakReport session; ///< セッション開始時との差分の報告。
    float            elapsed        = 0.0f; ///< 最後の更新からの経過時間 [秒]。
    float            refreshInterval = 0.5f; ///< 自動更新の間隔 [秒]。
    bool             autoRefresh    = true; ///< true なら一定間隔で自動更新する。
    bool             showPinned     = true; ///< ピン留めした項目を表示するなら true。
};

} // namespace

/// Profiler / Memory / Rendering 診断表示の UI 状態と表示用の派生データ。EditorApp が所有し、EditorContext 経由で各パネル・Operator・Tick が共有する。
/// @note 履歴本体 (所有履歴) は ProfilerHistory が持つ。ここは表示範囲・フィルター・派生行だけを保持する。
struct ProfilerViewState {
    ProfilerDisplayState profilerDisplay;   ///< 表示範囲とスパイク判定の cursor。
    ProfilerFilterState  profilerFilter;    ///< CPU 表のフィルターと選択。
    MemoryFilterState    memoryFilter;      ///< Memory 表のタグフィルター。
    RenderingFilterState renderingFilter;   ///< Rendering 表のパスフィルター。
    MemoryHistoryState   memHistory;        ///< Memory 履歴の派生表示。
    RenderingHistoryState renderHistory;    ///< Rendering (GPU) 履歴の派生表示。
    detail::ProfilerDisplayRows<CpuDisplayRow> cpuRows;                              ///< CPU 表の表示行。
    detail::ProfilerDisplayRows<CpuDisplayRow> cpuPassRows{128, 256 * 1024};         ///< GPU パス表に添える CPU 側の行。
    detail::ProfilerDisplayRows<detail::GpuDisplayRow> gpuRows{512, 1024 * 1024};    ///< GPU 表の表示行。
    AnalysisProfTree profTree;              ///< 選択フレームの CPU ツリー。
    AnalysisProfTree visibleProfTree;       ///< フィルター適用後の CPU ツリー。
    detail::ProfilerDisplayOrder cpuTreeOrder; ///< CPU ツリー表示順。
    detail::ProfilerDisplayOrder cpuFlatOrder; ///< CPU フラット表示順。
    detail::ProfilerDisplayOrder gpuOrder;     ///< GPU 表示順。
    std::unordered_map<std::string, size_t> cpuTreeRanks; ///< CPU ツリーのキーごとの並び順位。
    std::unordered_map<std::string, bool> cpuExpanded;    ///< CPU ツリーのキーごとの展開状態。
    ImGuiStorage cpuTreeStorage;            ///< CPU ツリーの ImGui 開閉状態。
    std::weak_ptr<const PerformanceCapture> displaySource; ///< 表示行の元になったキャプチャ。
    std::string displayGpuContext;          ///< 表示行の GPU 文脈 (シーン / View / 出力の組)。
    bool displayFrozen = false;             ///< 表示行が Freeze 中か。
    uint64_t displayGpuPhysical = 0;        ///< 表示行が参照した GPU 物理フレーム通し番号。
    uint64_t displayGpuEpoch = 0;           ///< 表示行が参照した GPU デバイス世代。
    bool displayHasGpuSource = false;       ///< 表示行に GPU 元データがあるか。
    AnalysisProfHistory profHistory;        ///< CPU 履歴の派生表示。
    std::weak_ptr<const PerformanceCapture> treeSource; ///< profTree の元になったキャプチャ。
    LiveResourceState liveResources;        ///< 生存リソース集計の表示キャッシュ。
    LeakDiffState leakDiff;                 ///< リーク差分の表示キャッシュ。
    std::string renderPlanText;             ///< InputTextMultiline は可変バッファを要求するので持つ、構成テキストの写し。
};

std::shared_ptr<ProfilerViewState> CreateProfilerViewState()
{
    return std::make_shared<ProfilerViewState>();
}

namespace {

std::string DisplayContext(const renderer::GpuProfilerViewMetadata& view, bool gpu)
{
    std::string result = std::to_string(view.sceneGeneration);
    if (gpu) result += "/" + std::to_string(view.viewId) + "/" + std::to_string(view.outputId)
        + "/" + std::to_string(view.outputGeneration);
    return result;
}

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

/// @brief 採取済みの履歴を、軸の拡大・移動とサンプル値の確認に対応したグラフで表示する。
/// @note X は保持済みの採取順であり、実フレーム番号や経過秒を表さない。
/// @see https://github.com/epezent/implot/blob/524f9fcd48d76c13fdf94c5ffbba8787a1ff7e39/implot.h ImPlotSpec と Setup API の契約。
void DrawAnalysisHistoryPlot(const char* plotId, const char* seriesLabel, const char* unit,
                             const std::vector<float>& values, const ImVec2& size, bool& autoFit,
                             const std::vector<RenderingSample>* gpuSamples = nullptr,
                             MemoryHistoryState* memory = nullptr)
{
    ImGui::PushID(plotId);
    ImGui::SameLine();
    ImGui::Checkbox("Auto fit", &autoFit);
    ImGui::SetItemTooltip("Fit the full history automatically. Turn off to zoom with the wheel,\n"
                          "pan by dragging, or zoom a range with the right mouse button.\n"
                          "Double-click to fit once; right-click for plot options.");

    // ImPlot の既定最小高さは 150 px。既存パネルが確保する小さな履歴領域に合わせる。
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotMinSize, ImVec2(1.0f, 1.0f));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(4.0f, 4.0f));
    ImPlot::PushStyleVar(ImPlotStyleVar_FitPadding, ImVec2(0.0f, 0.15f));
    if (ImPlot::BeginPlot(plotId, size, ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText)) {
        // 軸メニューの Auto-Fit と上のチェックボックスが別々の状態を持たないようにする。
        const ImPlotAxisFlags axisFlags = ImPlotAxisFlags_NoMenus
            | (autoFit ? ImPlotAxisFlags_AutoFit : ImPlotAxisFlags_None);
        ImPlot::SetupAxes(nullptr, unit, axisFlags, axisFlags);
        ImPlot::SetupAxisFormat(ImAxis_X1, "%.0f");
        ImPlot::SetupAxisLimitsConstraints(ImAxis_Y1, 0.0, DBL_MAX);
        ImPlot::SetupAxisZoomConstraints(ImAxis_X1, 1.0, DBL_MAX);
        if (memory && memory->applyLimits && !autoFit && memory->limits) {
            const auto& limits = *memory->limits;
            ImPlot::SetupAxesLimits(limits.X.Min, limits.X.Max, limits.Y.Min, limits.Y.Max, ImPlotCond_Always);
            memory->applyLimits = false;
        }

        ImPlotSpec lineSpec;
        lineSpec.LineColor = ImGui::GetStyleColorVec4(ImGuiCol_PlotLines);
        lineSpec.LineWeight = 1.5f;
        lineSpec.Marker = values.size() == 1u ? ImPlotMarker_Circle : ImPlotMarker_None;
        ImPlot::PlotLine(seriesLabel, values.data(), static_cast<int>(values.size()), 1.0, 0.0, lineSpec);
        if (memory) {
            memory->limits = ImPlot::GetPlotLimits();
        }

        if (ImPlot::IsPlotHovered() && !values.empty()) {
            const double sample = std::clamp(ImPlot::GetPlotMousePos().x, 0.0,
                                             static_cast<double>(values.size() - 1u));
            const std::size_t index = static_cast<std::size_t>(sample + 0.5);
            const double sampleX = static_cast<double>(index);
            const double sampleY = static_cast<double>(values[index]);
            ImPlotSpec hoverSpec;
            hoverSpec.LineColor = ImGui::GetStyleColorVec4(ImGuiCol_PlotLinesHovered);
            hoverSpec.Marker = ImPlotMarker_Circle;
            hoverSpec.MarkerSize = 3.0f;
            hoverSpec.Flags = ImPlotItemFlags_NoLegend | ImPlotItemFlags_NoFit;
            ImPlot::PlotInfLines("##hoverSample", &sampleX, 1, hoverSpec);
            ImPlot::PlotScatter("##hoverValue", &sampleX, &sampleY, 1, hoverSpec);
            ImGui::BeginTooltip();
            ImGui::Text("%s\nSample %zu / %zu (oldest = 0)", seriesLabel, index, values.size() - 1u);
            if (std::isfinite(sampleY)) {
                ImGui::Text("%.3f %s", sampleY, unit);
            } else {
                ImGui::TextDisabled("Unavailable / no new measurement");
            }
            if (gpuSamples != nullptr && index < gpuSamples->size() && std::isfinite(sampleY)) {
                const auto& source = (*gpuSamples)[index];
                ImGui::Text("GPU application %llu / physical %llu\nObserved at CPU application %llu",
                            static_cast<unsigned long long>(source.applicationSerial),
                            static_cast<unsigned long long>(source.physicalSerial),
                            static_cast<unsigned long long>(source.observedSerial));
                ImGui::Text("Sum of %zu / %zu intervals%s", source.measuredIntervals, source.intervalCount,
                    source.partial ? " (partial capture)" : "");
            }
            ImGui::EndTooltip();
        }
        ImPlot::EndPlot();
    }
    ImPlot::PopStyleVar(3);
    ImGui::PopID();
}

/// @brief Unity Profiler に近い粒度で処理を読むための表示カテゴリ。
/// @note スコープ名ごとのランダム色は細かすぎるため、Rendering/Scripts/Physics 等の大枠へまとめる。

/// @brief byte 数をデバッグ UI 向けに読みやすい単位へ変換する。
/// @note MemoryStats は byte で保持するが、パネルでは KB / MB の方が増減を把握しやすい。
const char* FormatBytes(std::size_t bytes, char (&buffer)[32])
{
    constexpr double KB = 1024.0;
    constexpr double MB = 1024.0 * 1024.0;

    if (bytes >= static_cast<std::size_t>(MB)) {
        std::snprintf(buffer, sizeof(buffer), "%.2f MB", static_cast<double>(bytes) / MB);
    } else if (bytes >= static_cast<std::size_t>(KB)) {
        std::snprintf(buffer, sizeof(buffer), "%.2f KB", static_cast<double>(bytes) / KB);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%zu B", bytes);
    }
    return buffer;
}

/// @brief MemoryStats の 1 行を描画する。
/// @note used / peak / count を同じ列で並べ、タグ別メモリの比較を容易にする。
void DrawStatsRow(const char* label, const fbzz::core::MemoryStats& stats)
{
    char used[32]{};
    char peak[32]{};
    char capacity[32]{};

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(label);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(FormatBytes(stats.used, used));
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(FormatBytes(stats.peakUsed, peak));
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(FormatBytes(stats.capacity, capacity));
    ImGui::TableNextColumn();
    ImGui::Text("%zu", stats.activeCount);
    ImGui::TableNextColumn();
    ImGui::Text("%zu / %zu", stats.allocationCount, stats.freeCount);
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


enum class AnalysisProfCol : int { Name = 0, Category = 1, Total = 2, Self = 3, Share = 4, Calls = 5, Avg = 6, Peak = 7, State = 8, Count = 9 };

struct AnalysisProfSort {
    AnalysisProfCol column     = AnalysisProfCol::Count;  ///< Count = 並べ替えなし (初回観測順)
    bool            descending = true; ///< true なら降順で並べる。
};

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

void DrawSelectedFrameTime(ProfilerViewState& st, ProfilerHistoryStore& store, float targetMs, float height)
{
    const auto& selected = store.Performance().selected;
    if (!selected) {
        ImGui::TextDisabled("No completed Performance capture.");
        return;
    }
    ImGui::TextColored(widgets::FrameBudgetColor(static_cast<float>(selected->cpuFrameElapsedMs), targetMs),
        "Main thread frame elapsed %.3f ms", selected->cpuFrameElapsedMs);
    if (selected->wallFrameIntervalAvailable) {
        ImGui::Text("Measured frame interval %.3f ms", selected->wallFrameIntervalMs);
    } else {
        ImGui::TextDisabled("Measured frame interval unavailable.");
    }
    if (!st.profHistory.elapsedMs.empty()) {
        const std::vector<float> values(st.profHistory.elapsedMs.begin(), st.profHistory.elapsedMs.end());
        DrawAnalysisHistoryPlot("##cpuElapsedHistory", "Main thread frame elapsed (includes waits)", "ms", values,
                                {-FLT_MIN, height}, st.profHistory.elapsedAutoFit);
    }
}

const AnalysisProfHistory::Stat* FindAnalysisProfStat(ProfilerViewState& st, const std::string& key)
{
    const auto it = st.profHistory.stats.find(key);
    return it == st.profHistory.stats.end() ? nullptr : &it->second;
}

int AnalysisProfCategoryIndex(const char* name)
{
    for (int i = 1; i < k_profilerCategoryCount; ++i) {
        if (std::strcmp(k_profilerCategoryNames[i], name) == 0) {
            return i;
        }
    }
    return 0;
}

bool AnalysisProfMatches(ProfilerViewState& st, const char* name, const ProfilerCategory& category, double ms,
                         const std::string& nameFilter)
{
    if (!nameFilter.empty() && !util::StringUtils::ContainsCI(name, nameFilter)) {
        return false;
    }
    const int categoryIndex = st.profilerFilter.categoryFilterIndex;
    if (categoryIndex > 0 && std::strcmp(category.name, k_profilerCategoryNames[categoryIndex]) != 0) {
        return false;
    }
    if (st.profilerFilter.minMsFilter > 0.0f && ms < static_cast<double>(st.profilerFilter.minMsFilter)) {
        return false;
    }
    return true;
}

/// @note 比例フォントでも小数点の位置を縦に揃え、桁の大小を比較できるよう右寄せにする。
void AnalysisTextRight(const char* text, ImU32 color = 0)
{
    const float width = ImGui::CalcTextSize(text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > width) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - width);
    }
    if (color != 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
    }
    ImGui::TextUnformatted(text);
    if (color != 0) {
        ImGui::PopStyleColor();
    }
}

void AnalysisCellMs(double ms)
{
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f", ms);
    // 0.000 の並ぶ行は «ほぼ 0» なので薄くし、効いている行だけが目に入るようにする。
    AnalysisTextRight(text, ms < 0.0005 ? EditorTheme::ColorU32(ThemeColor::TextFaint) : 0);
}

/// @brief セル幅いっぱいに割合の棒を敷き、上に百分率を重ねる。
/// @note 固定幅にすると深いスコープほどインデントで棒の起点がずれ、横並びで比較できなくなる。
void AnalysisShareBar(double value, double total, ImU32 color)
{
    const double frac = total > 0.0 ? std::clamp(value / total, 0.0, 1.0) : 0.0;
    const ImVec2 p    = ImGui::GetCursorScreenPos();
    const float  w    = ImGui::GetContentRegionAvail().x;
    const float  h    = ImGui::GetTextLineHeight();
    ImDrawList*  dl   = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, { p.x + w, p.y + h }, EditorTheme::ColorU32(ThemeColor::Field, 0.8f), 2.0f);
    dl->AddRectFilled(p, { p.x + w * static_cast<float>(frac), p.y + h },
                      (color & ~IM_COL32_A_MASK) | (150u << IM_COL32_A_SHIFT), 2.0f);
    char text[16];
    std::snprintf(text, sizeof(text), "%.1f%%", frac * 100.0);
    AnalysisTextRight(text);
}

/// @brief カテゴリ別 Self 時間の積み上げバーと、押すと絞り込める凡例。
/// @note Self で積む。Total だと入れ子のぶん同じ時間を何重にも数える。
void DrawAnalysisProfCategoryBar(ProfilerViewState& st, const AnalysisProfTree& tree)
{
    if (!tree.complete || std::any_of(tree.nodes.begin(), tree.nodes.end(), [](const auto& node) { return !node.selfAvailable; })) {
        ImGui::TextDisabled("Self breakdown unavailable for external, faulted or incomplete intervals.");
        return;
    }
    struct Total {
        const char* name; ///< カテゴリー名。
        ImU32       color; ///< カテゴリーの表示色。
        double      ms; ///< カテゴリーの合計時間 [ms]。
    };
    std::vector<Total> totals;
    double sum = 0.0;
    for (const AnalysisProfNode& node : tree.nodes) {
        auto it = std::find_if(totals.begin(), totals.end(), [&](const Total& t) {
            return std::strcmp(t.name, node.category.name) == 0;
        });
        if (it == totals.end()) {
            totals.push_back({ node.category.name, node.category.color, 0.0 });
            it = totals.end() - 1;
        }
        it->ms += node.selfMs;
        sum    += node.selfMs;
    }
    if (sum <= 0.0) {
        return;
    }
    std::sort(totals.begin(), totals.end(), [](const Total& a, const Total& b) { return AnalysisProfCategoryIndex(a.name) < AnalysisProfCategoryIndex(b.name); });

    const float  width  = (std::max)(ImGui::GetContentRegionAvail().x, 1.0f);
    const float  height = ImGui::GetTextLineHeight() * 0.7f;
    const ImVec2 p      = ImGui::GetCursorScreenPos();
    ImDrawList*  dl     = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##profCategoryBar", { width, height });
    const bool  hovered = ImGui::IsItemHovered();
    const float mouseX  = ImGui::GetIO().MousePos.x;
    float x = p.x;
    for (const Total& t : totals) {
        const float w = width * static_cast<float>(t.ms / sum);
        dl->AddRectFilled({ x, p.y }, { x + w, p.y + height }, t.color);
        if (hovered && mouseX >= x && mouseX < x + w) {
            ImGui::SetTooltip("%s  %.3f ms  (%.1f%%)", t.name, t.ms, t.ms / sum * 100.0);
        }
        x += w;
    }

    const float lineH = ImGui::GetTextLineHeight();
    const float sq    = lineH * 0.6f;
    for (std::size_t i = 0; i < totals.size(); ++i) {
        const Total& t = totals[i];
        char label[96];
        std::snprintf(label, sizeof(label), "%s %.2f ms", t.name, t.ms);
        const float chipW = sq + 4.0f + ImGui::CalcTextSize(label).x;
        if (i > 0) {
            ImGui::SameLine(0.0f, ImGui::GetStyle().ItemSpacing.x * 2.0f);
            if (ImGui::GetContentRegionAvail().x < chipW) {
                ImGui::NewLine();
            }
        }

        const int    categoryIndex = AnalysisProfCategoryIndex(t.name);
        const bool   active        = categoryIndex != 0 && st.profilerFilter.categoryFilterIndex == categoryIndex;
        const ImVec2 cp            = ImGui::GetCursorScreenPos();
        ImGui::PushID(t.name);
        if (ImGui::InvisibleButton("##chip", { chipW, lineH }))
            st.profilerFilter.categoryFilterIndex = active ? 0 : categoryIndex;
        ImGui::PopID();
        const bool chipHovered = ImGui::IsItemHovered();
        if (chipHovered) {
            if (active) {
                ImGui::SetTooltip("Click to clear the category filter");
            } else {
                ImGui::SetTooltip("Click to show only %s", t.name);
            }
        }

        dl->AddRectFilled({ cp.x, cp.y + (lineH - sq) * 0.5f }, { cp.x + sq, cp.y + (lineH + sq) * 0.5f },
                          t.color, 2.0f);
        dl->AddText({ cp.x + sq + 4.0f, cp.y },
                    EditorTheme::ColorU32((active || chipHovered) ? ThemeColor::Text : ThemeColor::TextMuted),
                    label);
        if (active) {
            dl->AddLine({ cp.x, cp.y + lineH }, { cp.x + chipW, cp.y + lineH }, t.color, 1.5f);
        }
    }
}

AnalysisProfSort ReadAnalysisProfSort()
{
    AnalysisProfSort sort;
    if (const ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
        sort.column     = static_cast<AnalysisProfCol>(specs->Specs[0].ColumnUserID);
        sort.descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
    }
    return sort;
}

/// @note Node と FlatRow は同じ名前のメンバーを持つので、並べ替えとセル描画を共有する。
template <class Row>
double AnalysisProfNumeric(ProfilerViewState& st, const Row& row, AnalysisProfCol column, bool flat)
{
    switch (column) {
    case AnalysisProfCol::Total:
        return row.totalMs;
    case AnalysisProfCol::Self:
        return row.selfMs;
    case AnalysisProfCol::Share:
        return flat ? row.selfMs : row.totalMs;
    case AnalysisProfCol::Calls:
        return static_cast<double>(row.calls);
    case AnalysisProfCol::Avg: {
        const AnalysisProfHistory::Stat* stat = FindAnalysisProfStat(st, row.key);
        return stat ? stat->avg : 0.0;
    }
    case AnalysisProfCol::Peak: {
        const AnalysisProfHistory::Stat* stat = FindAnalysisProfStat(st, row.key);
        return stat ? stat->peak : 0.0;
    }
    default:
        return 0.0;
    }
}

template <class Row>
bool AnalysisProfLess(ProfilerViewState& st, const Row& a, const Row& b, const AnalysisProfSort& sort, bool flat)
{
    int cmp = 0;
    if (sort.column == AnalysisProfCol::Name) {
        cmp = std::strcmp(a.name, b.name);
    } else if (sort.column == AnalysisProfCol::Category) {
        cmp = std::strcmp(a.category.name, b.category.name);
    } else {
        const double va = AnalysisProfNumeric(st, a, sort.column, flat);
        const double vb = AnalysisProfNumeric(st, b, sort.column, flat);
        cmp = (va < vb) ? -1 : (va > vb ? 1 : 0);
    }
    return sort.descending ? cmp > 0 : cmp < 0;
}

template <class Row>
void DrawAnalysisProfValueCells(ProfilerViewState& st, const Row& row, bool flat, double frameMs)
{
    const auto entry = std::find_if(st.cpuRows.Rows().begin(), st.cpuRows.Rows().end(), [&](const auto& value) { return value.value.key == row.key; });
    const bool retained = entry != st.cpuRows.Rows().end() && !entry->present;
    const auto timeCell = [&](double ms, bool available, bool lastAvailable) {
        if (retained && lastAvailable) {
            char value[48];
            std::snprintf(value, sizeof(value), "%.3f last", ms);
            ImGui::TextDisabled("%s", value);
        } else if (available) {
            AnalysisCellMs(ms);
        } else {
            ImGui::TextDisabled("unavailable");
        }
    };
    ImGui::TableNextColumn();
    {
        const ImVec2 p  = ImGui::GetCursorScreenPos();
        const float  lh = ImGui::GetTextLineHeight();
        const float  sq = lh * 0.55f;
        ImGui::GetWindowDrawList()->AddRectFilled({ p.x, p.y + (lh - sq) * 0.5f },
                                                  { p.x + sq, p.y + (lh + sq) * 0.5f },
                                                  row.category.color, 2.0f);
        ImGui::SetCursorScreenPos({ p.x + sq + 4.0f, p.y });
        ImGui::TextDisabled("%s", row.category.name);
    }
    ImGui::TableNextColumn();
    timeCell(row.totalMs, row.totalAvailable, entry != st.cpuRows.Rows().end() && entry->value.totalAvailable);
    ImGui::TableNextColumn();
    timeCell(row.selfMs, row.selfAvailable, entry != st.cpuRows.Rows().end() && entry->value.selfAvailable);
    ImGui::TableNextColumn();
    if (flat ? row.selfAvailable : row.totalAvailable) {
        AnalysisShareBar(flat ? row.selfMs : row.totalMs, frameMs, row.category.color);
    } else {
        ImGui::TextDisabled("unavailable");
    }
    ImGui::TableNextColumn();
    {
        char calls[16];
        std::snprintf(calls, sizeof(calls), "%d", row.calls);
        if (retained) {
            ImGui::TextDisabled("--");
        } else {
            AnalysisTextRight(calls, row.calls <= 1 ? EditorTheme::ColorU32(ThemeColor::TextFaint) : 0);
        }
    }
    ImGui::TableNextColumn();
    if (retained) {
        ImGui::TextDisabled("missing / %llu frames", static_cast<unsigned long long>(st.cpuRows.Serial() - entry->lastSeenFrame));
    } else {
        ImGui::TextDisabled("%s", row.totalAvailable ? "measured" : "unavailable");
    }
    const AnalysisProfHistory::Stat* stat = FindAnalysisProfStat(st, row.key);
    ImGui::TableNextColumn();
    if (stat && stat->available) {
        AnalysisCellMs(stat->avg);
    } else {
        ImGui::TextDisabled("unavailable");
    }
    ImGui::TableNextColumn();
    if (stat && stat->available) {
        AnalysisCellMs(stat->peak);
    } else {
        ImGui::TextDisabled("unavailable");
    }
}

constexpr ImGuiTableFlags kAnalysisProfTableFlags =
    ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
    ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
    ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;

void SetupAnalysisProfColumns(bool flat)
{
    const float fontH = ImGui::GetFontSize();
    const float numW  = fontH * 7.0f;
    const ImGuiTableColumnFlags num = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide,
                            0.0f, static_cast<ImGuiID>(AnalysisProfCol::Name));
    ImGui::TableSetupColumn("Category", ImGuiTableColumnFlags_WidthFixed, fontH * 6.0f,
                            static_cast<ImGuiID>(AnalysisProfCol::Category));
    ImGui::TableSetupColumn("Inclusive ms", num, numW, static_cast<ImGuiID>(AnalysisProfCol::Total));
    // Flat は «自分で使った時間» の多い順が本題なので、最初から Self で並べる。
    ImGui::TableSetupColumn("Self ms", num | (flat ? ImGuiTableColumnFlags_DefaultSort : 0), numW,
                            static_cast<ImGuiID>(AnalysisProfCol::Self));
    ImGui::TableSetupColumn("% Roots", num, fontH * 6.0f, static_cast<ImGuiID>(AnalysisProfCol::Share));
    ImGui::TableSetupColumn("Calls", num, fontH * 3.2f, static_cast<ImGuiID>(AnalysisProfCol::Calls));
    ImGui::TableSetupColumn("Observation", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort,
        fontH * 9.0f, static_cast<ImGuiID>(AnalysisProfCol::State));
    ImGui::TableSetupColumn(flat ? "Avg self ms" : "Avg incl ms", num, numW, static_cast<ImGuiID>(AnalysisProfCol::Avg));
    ImGui::TableSetupColumn(flat ? "Peak self ms" : "Peak incl ms", num, numW, static_cast<ImGuiID>(AnalysisProfCol::Peak));
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
}

struct AnalysisProfTreeDraw {
    const std::vector<char>* visible = nullptr; ///< ツリーの各ノードを表示するかの印。
    AnalysisProfSort         sort; ///< 並べ替えの設定。
    bool                     filterActive = false; ///< 絞り込みが有効なら true。
    double                   frameMs      = 0.0; ///< フレーム全体の時間 [ms]。割合の分母に使う。
};

void SortAnalysisProfNodes(ProfilerViewState& st, std::vector<int>& ids, const AnalysisProfSort& sort)
{
    if (sort.column == AnalysisProfCol::Count) {
        return;
    }
    std::stable_sort(ids.begin(), ids.end(), [&](int a, int b) {
        return st.cpuTreeRanks.at(st.visibleProfTree.nodes[static_cast<size_t>(a)].key)
            < st.cpuTreeRanks.at(st.visibleProfTree.nodes[static_cast<size_t>(b)].key);
    });
}

void ToggleAnalysisProfSelection(ProfilerViewState& st, const std::string& key, const char* label)
{
    if (st.profilerFilter.selectedKey == key) {
        st.profilerFilter.selectedKey.clear();
    } else {
        st.profilerFilter.selectedKey   = key;
        st.profilerFilter.selectedLabel = label;
    }
    st.profHistory.autoFit = true;
}

void DrawAnalysisProfTreeRow(ProfilerViewState& st, int index, const AnalysisProfTreeDraw& dc)
{
    const AnalysisProfNode& node = st.visibleProfTree.nodes[static_cast<std::size_t>(index)];
    std::vector<int> children;
    for (const int child : node.children) {
        if ((*dc.visible)[static_cast<std::size_t>(child)]) {
            children.push_back(child);
        }
    }
    SortAnalysisProfNodes(st, children, dc.sort);

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_OpenOnDoubleClick;
    if (children.empty()) {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }
    if (st.profilerFilter.selectedKey == node.key) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    // 絞り込み中は一致した行の祖先をすべて開く。閉じたままだと «一致したのに見えない» になる。
    if (dc.filterActive) {
        ImGui::SetNextItemOpen(true);
    } else if (const auto saved = st.cpuExpanded.find(node.key); saved != st.cpuExpanded.end()) {
        ImGui::SetNextItemOpen(saved->second);
    } else if (node.depth < 2) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }

    const bool open = ImGui::TreeNodeEx(node.key.c_str(), flags, "%s", node.name);
    if (!dc.filterActive && !children.empty()) {
        st.cpuExpanded[node.key] = open;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
        ToggleAnalysisProfSelection(st, node.key, node.name);
    }
    ImGui::SetItemTooltip("%s", node.key.c_str());

    DrawAnalysisProfValueCells(st, node, false, dc.frameMs);

    if (open && !children.empty()) {
        for (const int child : children) {
            DrawAnalysisProfTreeRow(st, child, dc);
        }
        ImGui::TreePop();
    }
}

void DrawAnalysisProfTreeTable(ProfilerViewState& st, float height)
{
    const std::string nameFilter(st.profilerFilter.nameFilter);
    const bool filterActive = !nameFilter.empty() || st.profilerFilter.categoryFilterIndex > 0 ||
                              st.profilerFilter.minMsFilter > 0.0f;

    // nodes は親が子より前に並ぶので、後ろから回せば子の判定が先に済む。
    std::vector<char> visible(st.visibleProfTree.nodes.size(), 0);
    for (std::size_t i = st.visibleProfTree.nodes.size(); i-- > 0;) {
        const AnalysisProfNode& node = st.visibleProfTree.nodes[i];
        bool show = !filterActive || AnalysisProfMatches(st, node.name, node.category, node.totalMs, nameFilter);
        for (std::size_t c = 0; !show && c < node.children.size(); ++c) {
            show = visible[static_cast<std::size_t>(node.children[c])] != 0;
        }
        visible[i] = show ? 1 : 0;
    }

    if (!ImGui::BeginTable("ProfilerTree##Analysis", static_cast<int>(AnalysisProfCol::Count),
                           kAnalysisProfTableFlags | ImGuiTableFlags_SortTristate, { 0.0f, height })) {
        return;
    }
    SetupAnalysisProfColumns(false);

    AnalysisProfTreeDraw dc;
    dc.visible      = &visible;
    dc.sort         = ReadAnalysisProfSort();
    dc.filterActive = filterActive;
    dc.frameMs      = st.profTree.frameMs;

    std::vector<int> ordered;
    for (size_t i = 0; i < st.visibleProfTree.nodes.size(); ++i) {
        ordered.push_back(static_cast<int>(i));
    }
    auto* specs = ImGui::TableGetSortSpecs();
    st.cpuTreeOrder.Apply(ordered, [&](int i) -> const std::string& { return st.visibleProfTree.nodes[static_cast<size_t>(i)].key; }, [&](int a, int b) { return dc.sort.column != AnalysisProfCol::Count && AnalysisProfLess(st, st.visibleProfTree.nodes[static_cast<size_t>(a)], st.visibleProfTree.nodes[static_cast<size_t>(b)], dc.sort, false); }, static_cast<int>(dc.sort.column) * 2 + static_cast<int>(dc.sort.descending), ImGui::GetTime() * 1000.0, specs && specs->SpecsDirty);
    if (specs) {
        specs->SpecsDirty = false;
    }
    st.cpuTreeRanks.clear();
    for (size_t i = 0; i < ordered.size(); ++i) {
        st.cpuTreeRanks.emplace(st.visibleProfTree.nodes[static_cast<size_t>(ordered[i])].key, i);
    }

    std::vector<int> roots;
    for (const int root : st.visibleProfTree.roots) {
        if (visible[static_cast<std::size_t>(root)]) {
            roots.push_back(root);
        }
    }
    SortAnalysisProfNodes(st, roots, dc.sort);
    // Retired scope IDs must not accumulate in ImGui's window storage; bounded saved expansion is authoritative.
    ImGuiStorage* previousStorage = ImGui::GetStateStorage();
    st.cpuTreeStorage.Clear();
    ImGui::SetStateStorage(&st.cpuTreeStorage);
    ImGui::PushID(static_cast<int>(st.cpuRows.Generation()));
    for (const int root : roots) {
        DrawAnalysisProfTreeRow(st, root, dc);
    }
    ImGui::PopID();
    ImGui::SetStateStorage(previousStorage);

    if (roots.empty()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("No scopes match the filters.");
    }
    ImGui::EndTable();
}

void DrawAnalysisProfFlatTable(ProfilerViewState& st, float height)
{
    const std::string nameFilter(st.profilerFilter.nameFilter);
    std::vector<int> rows;
    rows.reserve(st.visibleProfTree.flat.size());
    for (std::size_t i = 0; i < st.visibleProfTree.flat.size(); ++i) {
        const AnalysisProfFlatRow& row = st.visibleProfTree.flat[i];
        if (!AnalysisProfMatches(st, row.name, row.category, row.selfMs, nameFilter)) {
            continue;
        }
        rows.push_back(static_cast<int>(i));
    }

    if (!ImGui::BeginTable("ProfilerFlat##Analysis", static_cast<int>(AnalysisProfCol::Count),
                           kAnalysisProfTableFlags, { 0.0f, height })) {
        return;
    }
    SetupAnalysisProfColumns(true);

    const AnalysisProfSort sort = ReadAnalysisProfSort();
    auto* specs = ImGui::TableGetSortSpecs();
    st.cpuFlatOrder.Apply(rows, [&](int i) -> const std::string& { return st.visibleProfTree.flat[static_cast<size_t>(i)].key; }, [&](int a, int b) { return sort.column != AnalysisProfCol::Count && AnalysisProfLess(st, st.visibleProfTree.flat[static_cast<size_t>(a)], st.visibleProfTree.flat[static_cast<size_t>(b)], sort, true); }, static_cast<int>(sort.column) * 2 + static_cast<int>(sort.descending), ImGui::GetTime() * 1000.0, specs && specs->SpecsDirty);
    if (specs) {
        specs->SpecsDirty = false;
    }

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const AnalysisProfFlatRow& row = st.visibleProfTree.flat[static_cast<std::size_t>(rows[static_cast<std::size_t>(i)])];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(row.key.c_str());
            if (ImGui::Selectable(row.name, st.profilerFilter.selectedKey == row.key,
                                  ImGuiSelectableFlags_SpanAllColumns)) {
                ToggleAnalysisProfSelection(st, row.key, row.name);
            }
            ImGui::PopID();
            DrawAnalysisProfValueCells(st, row, true, st.profTree.frameMs);
        }
    }
    if (rows.empty()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("No scopes match the filters.");
    }
    ImGui::EndTable();
}

/// @brief 選択行 (無ければフレーム全体) の履歴。表の下へ常に出す。
void DrawAnalysisProfGraph(ProfilerViewState& st)
{
    const bool hasSelection = !st.profilerFilter.selectedKey.empty();
    if (hasSelection) {
        const auto entry = std::find_if(st.cpuRows.Rows().begin(), st.cpuRows.Rows().end(), [&](const auto& row) { return row.value.key == st.profilerFilter.selectedKey; });
        ImGui::TextDisabled("Selected row: %s", entry == st.cpuRows.Rows().end() ? "expired or outside this captured frame" : entry->present ? "present" : "missing; last observation retained");
    }
    const auto values = detail::AnalysisProfSeriesValues(st.profHistory, hasSelection ? st.profilerFilter.selectedKey : std::string{});
    float peak = 0.0f;
    double sum = 0.0;
    size_t validCount = 0;
    for (const float value : values) {
        if (!std::isfinite(value)) {
            continue;
        }
        peak = (std::max)(peak, value);
        sum += value;
        ++validCount;
    }
    ImGui::TextUnformatted(hasSelection ? st.profilerFilter.selectedLabel.c_str() : "Root scope sum (may overlap)");
    ImGui::SameLine();
    if (validCount == 0) {
        ImGui::TextDisabled("No measured history; time unavailable.");
    } else {
        if (!values.empty() && std::isfinite(values.back())) {
            ImGui::TextDisabled("last %.3f ms", static_cast<double>(values.back()));
        } else {
            ImGui::TextDisabled("latest unavailable");
        }
        ImGui::SameLine();
        ImGui::TextDisabled("avg %.3f / peak %.3f ms (%zu measured, %zu unavailable)",
            sum / static_cast<double>(validCount), static_cast<double>(peak), validCount, values.size() - validCount);
    }
    if (hasSelection) {
        ImGui::SameLine();
        if (ImGui::SmallButton("x##profGraphClose")) {
            st.profilerFilter.selectedKey.clear();
            st.profHistory.autoFit = true;
        }
        ImGui::SetItemTooltip("Back to the frame total");
    }

    const float height = (std::max)(ImGui::GetFontSize() * 2.5f, ImGui::GetContentRegionAvail().y);
    if (values.empty()) {
        ImGui::TextDisabled("No history yet.");
        return;
    }
    DrawAnalysisHistoryPlot("##profHistory", hasSelection ? st.profilerFilter.selectedLabel.c_str() : "Root scope sum (may overlap)",
                             "ms", values, { -FLT_MIN, height }, st.profHistory.autoFit);
}

/// @brief Console から «問題» だけを抜き出して報告へ足す。
/// @note リークの相談は «残っているリソース» と «そのとき出ていた警告» が揃って初めて意味を持つため、まとめて出す。
std::string FormatConsoleProblems(const ConsoleSink* sink, std::size_t maxLines = 200)
{
    if (sink == nullptr) {
        return {};
    }

    std::vector<const core::LogEntry*> problems;
    for (const core::LogEntry& entry : sink->GetEntries()) {
        if (entry.level == core::LogLevel::WARNING || entry.level == core::LogLevel::LOG_ERROR) {
            problems.push_back(&entry);
        }
    }
    if (problems.empty()) {
        return "\n-- console (warnings & errors) --\n(none)\n";
    }

    // 直近から maxLines 件。古い方を落とすのは、原因より結果が後に出るため。
    const std::size_t begin = (problems.size() > maxLines) ? problems.size() - maxLines : 0;

    std::string out = "\n-- console (warnings & errors) --\n";
    if (begin > 0) {
        out += "(older " + std::to_string(begin) + " lines omitted)\n";
    }
    for (std::size_t i = begin; i < problems.size(); ++i) {
        out += (problems[i]->level == core::LogLevel::LOG_ERROR) ? "[ERROR] " : "[WARN ] ";
        out += problems[i]->message;
        out += '\n';
    }
    return out;
}

/// @brief 押した瞬間のメモリ報告と Console の問題一覧を一括でコピーする。
void DrawCopyReportButton(EditorContext& ctx)
{
    const bool ready = (ctx.resources != nullptr && ctx.memoryLeakDiff != nullptr);
    ImGui::BeginDisabled(!ready);
    if (ImGui::Button("Copy report##memory") && ready) {
        std::string text = FormatMemoryReport(*ctx.resources, *ctx.memoryLeakDiff);
        text += FormatConsoleProblems(ctx.consoleSink);
        ImGui::SetClipboardText(text.c_str());
        Toast::Success("Copied the memory report to the clipboard");
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("生存リソースを発生位置ごとに畳んだ一覧 (全件) + 基準からの差分 +\n"
                          "直近の Play->Stop の差分 + Console の警告・エラーを 1 つの文へ。\n"
                          "そのまま貼り付けて共有できます。");
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Console 側は Console パネルの Copy Visible / Copy Selected でも取れます。");
    }
    ImGui::Separator();
}

/// @brief "file:line" から該当行を外部エディターで開くボタンを表示する。
void DrawOriginButton(const std::string& origin, int id)
{
    const std::size_t colon = origin.find_last_of(':');
    const std::size_t slash = origin.find_last_of("/\\");
    // パス全体は列に収まらない。表示はファイル名だけにして、全体はツールチップへ。
    const std::string shortOrigin =
        (slash == std::string::npos) ? origin : origin.substr(slash + 1);

    ImGui::PushID(id);
    if (ImGui::SmallButton(shortOrigin.c_str()) && colon != std::string::npos) {
        OpenSourceInExternalEditor(origin.substr(0, colon),
                                   std::atoi(origin.c_str() + colon + 1));
    }
    ImGui::PopID();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", origin.c_str());
    }
}

/// @brief 生存中の Renderer リソースを «発生位置ごと» に出す。
/// @note 同じ file:line の本数で並べる。撒いた数だけ増えているものが先頭に来る。
void DrawLiveResources(ProfilerViewState& st, EditorContext& ctx)
{
    if (ctx.resources == nullptr) {
        return;
    }

    constexpr float kRefreshInterval = 0.5f;
    st.liveResources.elapsed += ImGui::GetIO().DeltaTime;
    if (st.liveResources.elapsed >= kRefreshInterval || !st.liveResources.collected) {
        st.liveResources.elapsed   = 0.0f;
        st.liveResources.collected = true;
        st.liveResources.groups    = SummarizeLiveResources(*ctx.resources);
        st.liveResources.liveCount = 0;
        st.liveResources.liveBytes = 0;
        for (const MemoryLeakGroup& group : st.liveResources.groups) {
            st.liveResources.liveCount += group.count;
            st.liveResources.liveBytes += group.bytes;
        }
    }

    char bytes[32]{};
    ImGui::Separator();
    ImGui::Text("Live renderer resources: %zu (%s) / %zu origins",
                st.liveResources.liveCount,
                FormatBytes(st.liveResources.liveBytes, bytes),
                st.liveResources.groups.size());

    if (st.liveResources.groups.empty()) {
        return;
    }

    constexpr ImGuiTableFlags kFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;
    const float height =
        (std::min)(static_cast<float>(st.liveResources.groups.size()) * 22.0f + 28.0f, 200.0f);
    if (!ImGui::BeginTable("LiveResources##Analysis", 4, kFlags, { -1.0f, height })) {
        return;
    }

    ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 60.0f);
    ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 90.0f);
    ImGui::TableSetupColumn("Allocator", ImGuiTableColumnFlags_WidthFixed, 170.0f);
    ImGui::TableSetupColumn("Origin");
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    for (std::size_t i = 0; i < st.liveResources.groups.size(); ++i) {
        const MemoryLeakGroup& group = st.liveResources.groups[i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("x%zu", group.count);
        ImGui::TableNextColumn();
        char rowBytes[32]{};
        ImGui::TextUnformatted(FormatBytes(group.bytes, rowBytes));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(group.allocatorName.c_str());
        ImGui::TableNextColumn();
        DrawOriginButton(group.origin, static_cast<int>(i) + 0x10000);
    }
    ImGui::EndTable();
}

void DrawLeakRows(const MemoryLeakReport& report, const char* tableId)
{
    if (report.rows.empty()) {
        ImGui::TextDisabled("No origin grew since the baseline.");
        return;
    }

    constexpr ImGuiTableFlags kFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY;
    const float height = (std::min)(static_cast<float>(report.rows.size()) * 22.0f + 28.0f, 220.0f);
    if (!ImGui::BeginTable(tableId, 4, kFlags, { -1.0f, height })) {
        return;
    }

    ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 90.0f);
    ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 90.0f);
    ImGui::TableSetupColumn("Allocator", ImGuiTableColumnFlags_WidthFixed, 150.0f);
    ImGui::TableSetupColumn("Origin");
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    for (std::size_t i = 0; i < report.rows.size(); ++i) {
        const MemoryLeakRow& row = report.rows[i];
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Text("+%lld (%zu->%zu)", static_cast<long long>(row.countDelta), row.baseCount, row.nowCount);
        ImGui::TableNextColumn();
        char bytes[32]{};
        ImGui::TextUnformatted(FormatBytes(static_cast<std::size_t>((std::max)(row.bytesDelta,
                                                                              static_cast<std::ptrdiff_t>(0))),
                                           bytes));
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(row.allocatorName.c_str());
        ImGui::TableNextColumn();
        DrawOriginButton(row.origin, static_cast<int>(i));
    }
    ImGui::EndTable();
}

void DrawLeakReportSummary(const MemoryLeakReport& report)
{
    char bytes[32]{};
    const bool grew = report.Grew();
    const ImVec4 color = grew ? ImVec4(1.0f, 0.55f, 0.35f, 1.0f) : ImVec4(0.55f, 0.85f, 0.55f, 1.0f);
    ImGui::TextColored(color, "%s%s / %+lld resources  (live %zu)",
                       report.totalBytesDelta < 0 ? "-" : "+",
                       FormatBytes(static_cast<std::size_t>(report.totalBytesDelta < 0
                                                                ? -report.totalBytesDelta
                                                                : report.totalBytesDelta),
                                   bytes),
                       static_cast<long long>(report.totalCountDelta),
                       report.liveCount);

    // 合計が負のときは «増えた行» の表だけでは釣り合わない。返した側の頭を添える。
    if (report.totalBytesDelta < 0 && !report.shrunkRows.empty()) {
        const MemoryLeakRow& top = report.shrunkRows.front();
        char shrunkBytes[32]{};
        ImGui::TextDisabled("released: %zu origin(s), largest -%s  %s (%s)",
                            report.shrunkRows.size(),
                            FormatBytes(static_cast<std::size_t>(-top.bytesDelta), shrunkBytes),
                            top.allocatorName.c_str(),
                            top.origin.c_str());
    }
}

/// @brief Renderer リソースの «基準からの増分» を発生位置ごとに出す。
/// @note Live 一覧は «今あるもの» の羅列で Play/Stop の作り直しでは余分が読めないため、増えた発生位置だけを残す。
void DrawLeakDiff(ProfilerViewState& st, EditorContext& ctx)
{
    if (ctx.memoryLeakDiff == nullptr || ctx.resources == nullptr) {
        return;
    }

    MemoryLeakDiff& diff = *ctx.memoryLeakDiff;

    ImGui::Separator();
    ImGui::TextUnformatted("Leak diff (renderer resources)");

    if (ImGui::Button("Snapshot##leakDiff")) {
        diff.CaptureBaseline(*ctx.resources, "Manual");
        st.leakDiff.live = diff.Compare(*ctx.resources);
        st.leakDiff.elapsed = 0.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button("Compare now##leakDiff")) {
        st.leakDiff.live = diff.Compare(*ctx.resources);
        st.leakDiff.elapsed = 0.0f;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear##leakDiff")) {
        diff.ClearBaseline();
        // 累計の基準も一緒に捨てる。«ここから数え直す» が押した人の意図。
        diff.ClearSessionBaseline();
        st.leakDiff.live    = {};
        st.leakDiff.session = {};
    }
    ImGui::SameLine();
    ImGui::Checkbox("Auto##leakDiff", &st.leakDiff.autoRefresh);

    if (!diff.HasBaseline()) {
        ImGui::TextDisabled("No baseline. Press Snapshot, or start Play (a baseline is taken automatically).");
    } else {
        ImGui::TextDisabled("Baseline: %s (%zu resources)",
                            diff.GetBaselineLabel().c_str(), diff.GetBaselineCount());

        if (st.leakDiff.autoRefresh) {
            st.leakDiff.elapsed += ImGui::GetIO().DeltaTime;
            if (st.leakDiff.elapsed >= st.leakDiff.refreshInterval) {
                st.leakDiff.elapsed = 0.0f;
                // 比較は台帳の全走査なので、2 本まとめてこの間隔でだけ回す。
                st.leakDiff.live = diff.Compare(*ctx.resources);
                if (diff.HasSessionBaseline()) {
                    st.leakDiff.session = diff.CompareSession(*ctx.resources);
                }
            }
        }

        if (st.leakDiff.live.valid) {
            DrawLeakReportSummary(st.leakDiff.live);
            DrawLeakRows(st.leakDiff.live, "LeakDiffLive##Analysis");
        }
    }

    const MemoryLeakReport& pinned = diff.GetPinnedReport();
    if (pinned.valid) {
        ImGui::Spacing();
        ImGui::Checkbox("Last Play -> Stop##leakDiff", &st.leakDiff.showPinned);
        if (st.leakDiff.showPinned) {
            DrawLeakReportSummary(pinned);
            DrawLeakRows(pinned, "LeakDiffPinned##Analysis");
        }
    }

    // 累計。«初回だけ増えた» のか «毎回増える» のかは 1 往復では判定できない。
    const int cycles = diff.GetCycleCount();
    if (st.leakDiff.session.valid && cycles > 0) {
        ImGui::Spacing();
        ImGui::Text("Since first Play (%d cycles, last cycle %+lld resources)", cycles,
                    static_cast<long long>(diff.GetLastCycleCountDelta()));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("last cycle が 0 に落ち着けばリークではありません。\n"
                              "初回の Play で 1 度だけ増えるもの (Textures().Load / Shaders().Load /\n"
                              ".mat 解決のキャッシュ) は、2 往復目以降は増えません。\n"
                              "バイト数は RT の張り直し (ビューポートの寸法) で上下するため、\n"
                              "リークの判定には本数を見てください。");
        }
        DrawLeakReportSummary(st.leakDiff.session);
        DrawLeakRows(st.leakDiff.session, "LeakDiffSession##Analysis");
    }
}

}

void DrawPerformanceCpu(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float       sp    = style.ItemSpacing.x;
    const float       fontH = ImGui::GetFontSize();
    const auto btnW = [&](const char* s) { return ImGui::CalcTextSize(s, nullptr, true).x + style.FramePadding.x * 2.0f; };

    auto& performanceHistory = store.Performance();
    bool enabled = profiler::Profiler::IsEnabled();
    if (ImGui::Checkbox("Record", &enabled)) {
        OpArgs args;
        args.Set("recording", enabled);
        InvokeOperator(ctx, "profiler.performance.set_recording", args);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Freeze", &performanceHistory.frozen) && !performanceHistory.frozen && !performanceHistory.frames.empty()) {
        performanceHistory.selected = performanceHistory.frames.back();
    }
    ImGui::SameLine();
    if (ImGui::Button("Capture") && !performanceHistory.frames.empty()) {
        performanceHistory.selected = performanceHistory.frames.back();
        performanceHistory.frozen = true;
    }
    ImGui::SetItemTooltip("Select the latest completed capture and freeze this view.");
    const auto spike = performanceHistory.spike;
    if (spike) {
        ImGui::SameLine();
        char label[64];
        std::snprintf(label, sizeof(label), "Worst %.1f ms###profSpikeShow", spike->wallFrameIntervalMs);
        if (ImGui::Button(label)) {
            performanceHistory.selected = spike;
            performanceHistory.frozen = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x###profSpikeReset")) {
            performanceHistory.spike.reset();
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Options")) {
        ImGui::OpenPopup("##profOptions");
    }
    if (ImGui::BeginPopup("##profOptions")) {
        ImGui::SetNextItemWidth(fontH * 10.0f);
        ImGui::SliderInt("History", &st.profilerDisplay.historyFrameLimit, 10, 240, "%d frames");
        ImGui::Checkbox("Catch spikes over", &st.profilerDisplay.catchSpikes);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(fontH * 5.0f);
        ImGui::DragFloat("##spikeThreshold", &st.profilerDisplay.spikeThresholdMs, 0.5f, 1.0f, 1000.0f, "%.1f ms");
        st.profilerDisplay.spikeThresholdMs = (std::max)(1.0f, st.profilerDisplay.spikeThresholdMs);
        if (ImGui::Button("Clear history")) {
            store.ClearPerformance();
            st.profTree = {};
            st.profHistory = {};
            st.renderHistory = {};
            st.treeSource.reset();
            ClearDisplayRows(st);
        }
        ImGui::TextDisabled("Right-click the table header to show or hide columns.");
        ImGui::EndPopup();
    }
    if (!performanceHistory.frames.empty()) {
        int selectedIndex = static_cast<int>(performanceHistory.frames.size() - 1);
        for (size_t i = 0; i < performanceHistory.frames.size(); ++i)
            if (performanceHistory.frames[i] == performanceHistory.selected) {
                selectedIndex = static_cast<int>(i);
            }
        ImGui::SetNextItemWidth(fontH * 16.0f);
        if (ImGui::SliderInt("Captured frame", &selectedIndex, 0, static_cast<int>(performanceHistory.frames.size() - 1))) {
            performanceHistory.selected = performanceHistory.frames[static_cast<size_t>(selectedIndex)];
            performanceHistory.frozen = true;
        }
    }
    SyncPerformanceView(st, store);
    SyncRenderingView(st, store);
    ImGui::BeginChild("##cpuCaptureSummary", {0.0f, fontH * 15.0f});
    ImGui::TextDisabled("Live values; sort refresh 100 ms. Missing rows retained for 120 application frames.");
    if (!enabled) {
        ImGui::TextDisabled("Recording stopped; displaying retained captures.");
    }
    if (st.cpuRows.Limited()) {
        ImGui::TextDisabled("Display row limit reached (2048 rows / 2 MiB); some rows omitted.");
    }
    if (performanceHistory.budgetBlocked) {
        ImGui::TextDisabled("History paused: retained snapshot budget reached.");
    }
    if (st.profHistory.budgetLimited) {
        ImGui::TextDisabled("Scope history range reduced to its 4 MiB derived budget.");
    }
    if (st.profTree.unavailableReason != nullptr) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.2f, 1.0f), "%s", st.profTree.unavailableReason);
    }
    const auto taskStats = TaskSystem::GetStats();
    const double averageQueueWaitMs = taskStats.completedCount == 0 ? 0.0
        : taskStats.totalQueueWaitMs / static_cast<double>(taskStats.completedCount);
    const double averageExecutionMs = taskStats.completedCount == 0 ? 0.0
        : taskStats.totalExecutionMs / static_cast<double>(taskStats.completedCount);
    ImGui::Text("Live workers: pool %d (%d active, %d queued) + external %d",
        taskStats.workerCount, taskStats.activeCount, taskStats.queuedCount, taskStats.externalWorkerCount);
    ImGui::Text("Task wait avg %.3f / max %.3f ms; execution avg %.3f / max %.3f ms",
        averageQueueWaitMs, taskStats.maxQueueWaitMs, averageExecutionMs, taskStats.maxExecutionMs);
    if (taskStats.externalAudioWorkerCount > 0) {
        ImGui::TextDisabled("Audio stream workers: %d", taskStats.externalAudioWorkerCount);
    }
    if (taskStats.externalFluidWorkerCount > 0) {
        ImGui::TextDisabled("Volume fluid workers: %d", taskStats.externalFluidWorkerCount);
    }
    if (taskStats.externalOtherWorkerCount > 0) {
        ImGui::TextDisabled("Other external workers: %d", taskStats.externalOtherWorkerCount);
    }
    if (ctx.resources) {
        const auto& textureLoads = ctx.resources->Textures().GetSynchronousLoadStats();
        ImGui::Text("Sync texture loads: %llu (%llu failed), total %.3f ms, last %.3f ms, max %.3f ms",
            static_cast<unsigned long long>(textureLoads.attempts),
            static_cast<unsigned long long>(textureLoads.failures), textureLoads.totalMilliseconds,
            textureLoads.lastMilliseconds, textureLoads.maxMilliseconds);
        if (!textureLoads.lastPath.empty()) {
            ImGui::TextDisabled("Last synchronous texture: %s", textureLoads.lastPath.c_str());
        }
    }
    if (const auto& snapshot = performanceHistory.selected) {
        ImGui::Text("Session %llu / application frame %llu / internal frame %llu%s",
            static_cast<unsigned long long>(snapshot->captureSessionId), static_cast<unsigned long long>(snapshot->applicationFrameSerial),
            static_cast<unsigned long long>(snapshot->frameIndex), snapshot == performanceHistory.spike ? " / captured spike" : "");
        ImGui::Text("Main thread frame elapsed %.3f ms / root scope sum %.3f ms", snapshot->cpuFrameElapsedMs, snapshot->scopeRootSumMs);
        ImGui::TextDisabled("Elapsed includes waits. Inclusive rows include children; parallel durations can overlap.");
        if (snapshot->wallFrameIntervalAvailable) {
            ImGui::Text("Measured frame interval %.3f ms", snapshot->wallFrameIntervalMs);
        } else {
            ImGui::TextDisabled("Measured frame interval unavailable.");
        }
        ImGui::Text("CPU samples %u / capacity %u; filtered %u; dropped %u", snapshot->recordedSampleCount,
            snapshot->sampleCapacity, snapshot->filteredSampleCount, snapshot->droppedSampleCount);
        if (!snapshot->captureFilter.category.empty() || !snapshot->captureFilter.scope.empty())
            ImGui::TextDisabled("Collected category '%s', scope '%s'; scope totals cover this range only.",
                snapshot->captureFilter.category.c_str(), snapshot->captureFilter.scope.c_str());
        if (!snapshot->complete || snapshot->droppedSampleCount) {
            ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.2f, 1.0f), "INCOMPLETE CPU CAPTURE: scope totals are partial; narrow the collection range before recording.");
            ImGui::Text("Dropped: capacity %u / depth or suppression %u / descriptors %u; faulted %u / aborted %u",
                snapshot->capacityDroppedSampleCount, snapshot->depthDroppedSampleCount, snapshot->descriptorDroppedSampleCount,
                snapshot->faultedSampleCount, snapshot->abortedSampleCount);
        }
    }

    DrawAnalysisProfCategoryBar(st, st.profTree);
    ImGui::EndChild();

    if (ImGui::RadioButton("Hierarchy", !st.profilerFilter.flatView)) {
        st.profilerFilter.flatView = false;
        st.profHistory.autoFit = true;
    }
    ImGui::SetItemTooltip("Call tree. Same-named scopes under one parent are merged (see Calls).");
    ImGui::SameLine();
    if (ImGui::RadioButton("Flat", st.profilerFilter.flatView)) {
        st.profilerFilter.flatView = true;
        st.profHistory.autoFit = true;
    }
    ImGui::SetItemTooltip("Every scope summed across the frame, sorted by Self time.\n"
                          "Answers \"what spends the most time by itself?\"");
    ImGui::SameLine(0.0f, sp * 2.0f);

    ImGui::SetNextItemWidth(fontH * 7.0f);
    ImGui::Combo("##profCategory", &st.profilerFilter.categoryFilterIndex, k_profilerCategoryNames, k_profilerCategoryCount);
    ImGui::SetItemTooltip("Category");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(fontH * 6.0f);
    ImGui::DragFloat("##profMinMs", &st.profilerFilter.minMsFilter, 0.01f, 0.0f, 100.0f, "min %.2f ms");
    st.profilerFilter.minMsFilter = (std::max)(0.0f, st.profilerFilter.minMsFilter);
    ImGui::SetItemTooltip("Hide scopes faster than this (drag, or Ctrl+click to type)");
    ImGui::SameLine();

    const bool anyFilter = st.profilerFilter.nameFilter[0] != '\0' || st.profilerFilter.categoryFilterIndex > 0 ||
                           st.profilerFilter.minMsFilter > 0.0f;
    const float clearW = anyFilter ? btnW("Clear") + sp : 0.0f;
    ImGui::SetNextItemWidth((std::max)(fontH * 6.0f, ImGui::GetContentRegionAvail().x - clearW));
    ImGui::InputTextWithHint("##profSearch", "Search scopes...", st.profilerFilter.nameFilter,
                             sizeof(st.profilerFilter.nameFilter));
    if (anyFilter) {
        ImGui::SameLine();
        if (ImGui::Button("Clear##profFilter")) {
            st.profilerFilter.nameFilter[0]       = '\0';
            st.profilerFilter.categoryFilterIndex = 0;
            st.profilerFilter.minMsFilter         = 0.0f;
        }
    }

    if (st.visibleProfTree.nodes.empty()) {
        ImGui::Spacing();
        if (performanceHistory.selected) {
            ImGui::TextDisabled("Recorded frame contains no scopes.");
            DrawAnalysisProfGraph(st);
        } else {
            ImGui::TextDisabled("%s", enabled ? "Waiting for a completed capture." : "Record is stopped; no retained capture.");
        }
        return;
    }

    // 表とグラフで高さを分け合う (グラフが画面外へ押し出されないように、先に取り分ける)。
    const float graphH = fontH * 6.0f;
    const float tableH = (std::max)(fontH * 8.0f, ImGui::GetContentRegionAvail().y - graphH - style.ItemSpacing.y);
    if (st.profilerFilter.flatView) {
        DrawAnalysisProfFlatTable(st, tableH);
    } else {
        DrawAnalysisProfTreeTable(st, tableH);
    }

    DrawAnalysisProfGraph(st);
}

void DrawMemoryDebug(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    if (ctx.memorySystem == nullptr || !ctx.memorySystem->IsInitialized()) {
        ImGui::TextDisabled("MemorySystem is not initialized.");
        return;
    }

    const core::MemoryTracker& tracker = ctx.memorySystem->GetTracker();
    auto& memoryHistory = store.Memory();
    bool recording = store.IsMemoryRecording();
    if (ImGui::Checkbox("Record history", &recording)) {
        store.SetMemoryRecording(recording);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Freeze", &memoryHistory.frozen) && !memoryHistory.frozen && !memoryHistory.frames.empty()) {
        memoryHistory.selected = memoryHistory.frames.back();
    }
    ImGui::SameLine();
    if (ImGui::Button("Capture") && !memoryHistory.frames.empty()) {
        memoryHistory.selected = memoryHistory.frames.back();
        memoryHistory.frozen = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        store.ClearMemory();
        st.memHistory = {};
        return;
    }
    if (!memoryHistory.frames.empty()) {
        int index = static_cast<int>(memoryHistory.frames.size() - 1);
        for (size_t i = 0; i < memoryHistory.frames.size(); ++i)
            if (memoryHistory.frames[i] == memoryHistory.selected) {
                index = static_cast<int>(i);
            }
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        if (ImGui::SliderInt("Captured frame", &index, 0, static_cast<int>(memoryHistory.frames.size() - 1))) {
            memoryHistory.selected = memoryHistory.frames[static_cast<size_t>(index)];
            memoryHistory.frozen = true;
        }
    }
    SyncMemoryView(st, store);
    if (memoryHistory.budgetBlocked) {
        ImGui::TextDisabled("History paused: retained snapshot budget reached.");
    }
    if (!memoryHistory.selected) {
        ImGui::TextDisabled("No memory history yet.");
        return;
    }
    const auto selected = memoryHistory.selected;
    ImGui::Text("Session %llu / application frame %llu", static_cast<unsigned long long>(selected->captureSessionId),
        static_cast<unsigned long long>(selected->applicationFrameSerial));
    const core::MemoryStats frameStats = selected->frameAllocator;

    constexpr std::size_t kTagCount = static_cast<std::size_t>(core::MemoryTag::COUNT);
    std::vector<core::MemoryStats> tagStats(kTagCount);
    for (std::size_t i = 0; i < kTagCount && i < selected->tags.size(); ++i) {
        tagStats[i] = selected->tags[i].stats;
    }

    core::MemoryStats totalStats;
    for (const core::MemoryStats& stats : tagStats) {
        totalStats.used += stats.used;
        totalStats.peakUsed += stats.peakUsed;
        totalStats.capacity += stats.capacity;
        totalStats.allocationCount += stats.allocationCount;
        totalStats.freeCount += stats.freeCount;
        totalStats.activeCount += stats.activeCount;
    }

    if (!memoryHistory.frozen) {
        DrawCopyReportButton(ctx);
    }

    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("Filter tags##memory", st.memoryFilter.tagFilter, sizeof(st.memoryFilter.tagFilter));
    if (st.memoryFilter.tagFilter[0] != '\0') {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##memFilter")) {
            st.memoryFilter.tagFilter[0] = '\0';
        }
    }

    struct MemTagRow {
        const char* label; ///< メモリタグの表示名。
        core::MemoryStats stats; ///< メモリタグの使用量統計。
    };
    std::vector<MemTagRow> tagRows;
    tagRows.reserve(kTagCount);
    for (std::size_t i = 0; i < kTagCount && i < selected->tags.size(); ++i) {
        const char* tagName = selected->tags[i].name.c_str();
        if (st.memoryFilter.tagFilter[0] != '\0' &&
            std::strstr(tagName, st.memoryFilter.tagFilter) == nullptr) {
            continue;
        }
        tagRows.push_back({ tagName, tagStats[i] });
    }

    constexpr ImGuiTableFlags kMemTableFlags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Sortable;
    if (ImGui::BeginTable("MemoryStats##Analysis", 6, kMemTableFlags)) {
        ImGui::TableSetupColumn("Area",         ImGuiTableColumnFlags_NoSort);
        ImGui::TableSetupColumn("Used",         ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn("Peak",         ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn("Capacity",     ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn("Active",       ImGuiTableColumnFlags_PreferSortDescending);
        ImGui::TableSetupColumn("Alloc / Free", ImGuiTableColumnFlags_NoSort);
        ImGui::TableHeadersRow();

        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
            if (specs->SpecsDirty && specs->SpecsCount > 0) {
                const int col = specs->Specs[0].ColumnIndex;
                const bool desc = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
                std::sort(tagRows.begin(), tagRows.end(), [&](const MemTagRow& a, const MemTagRow& b) {
                    std::size_t av = 0, bv = 0;
                    if      (col == 1) {
                        av = a.stats.used;
                        bv = b.stats.used;
                    } else if (col == 2) {
                        av = a.stats.peakUsed;
                        bv = b.stats.peakUsed;
                    } else if (col == 3) {
                        av = a.stats.capacity;
                        bv = b.stats.capacity;
                    } else if (col == 4) {
                        av = a.stats.activeCount;
                        bv = b.stats.activeCount;
                    }
                    return desc ? av > bv : av < bv;
                });
                specs->SpecsDirty = false;
            }
        }

        DrawStatsRow("FrameAllocator", frameStats);
        DrawStatsRow("Tracked total", totalStats);
        for (const MemTagRow& row : tagRows) {
            DrawStatsRow(row.label, row.stats);
        }
        ImGui::EndTable();
    }

    ImGui::TextDisabled("Only RENDERER is instrumented; other tags stay 0 until their subsystems record into MemoryTracker.");
    if (!memoryHistory.frozen) {
        ImGui::SeparatorText("Live allocation diagnostics");
        ImGui::Text("Tracked allocations: %zu / %zu", tracker.GetActiveAllocationCount(), tracker.GetMaxTrackedAllocationCount());
        ImGui::Text("Dropped tracking entries: %zu", tracker.GetDroppedAllocationCount());
        DrawLiveResources(st, ctx);
        DrawLeakDiff(st, ctx);
    } else {
        ImGui::TextDisabled("Live allocation diagnostics paused while viewing a retained capture.");
    }

    if (!st.memHistory.tagUsedMB.empty()) {
        ImGui::Separator();
        ImGui::TextUnformatted("Memory history");

        // unordered_map の巡回順ではタグ選択の並びが変わるため、MemoryTag の宣言順を使う。
        std::vector<const char*> tagNames;
        tagNames.reserve(static_cast<std::size_t>(core::MemoryTag::COUNT));
        for (const auto& tag : selected->tags) {
            tagNames.push_back(tag.name.c_str());
        }

        int selIdx = 0;
        for (int i = 0; i < static_cast<int>(tagNames.size()); ++i) {
            if (st.memHistory.selectedTag == tagNames[static_cast<std::size_t>(i)]) {
                selIdx = i;
                break;
            }
        }
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::Combo("Tag##memGraph", &selIdx, tagNames.data(), static_cast<int>(tagNames.size()))) {
            st.memHistory.selectedTag = tagNames[static_cast<std::size_t>(selIdx)];
            st.memHistory.autoFit = true;
        }
        if (st.memHistory.selectedTag.empty() && !tagNames.empty()) {
            st.memHistory.selectedTag = tagNames[0];
        }

        // RENDERER 以外は追跡側が未実装であり、0 MB の測定結果として描画しない。
        const size_t instrumentedTag = static_cast<size_t>(core::MemoryTag::RENDERER);
        if (instrumentedTag >= selected->tags.size() ||
            st.memHistory.selectedTag != selected->tags[instrumentedTag].name) {
            ImGui::TextDisabled("History unavailable: this memory tag is not instrumented.");
            return;
        }
        const auto it = st.memHistory.tagUsedMB.find(st.memHistory.selectedTag);
        if (it != st.memHistory.tagUsedMB.end() && !it->second.empty()) {
            const std::vector<float> vals(it->second.begin(), it->second.end());
            ImGui::SameLine();
            ImGui::TextDisabled("%.3f MB", static_cast<double>(vals.back()));
            DrawAnalysisHistoryPlot("##memHistory", st.memHistory.selectedTag.c_str(), "MB", vals,
                                     { -1.0f, 60.0f }, st.memHistory.autoFit, nullptr, &st.memHistory);
        }
    }
}

namespace {

/// @brief RenderGraph の構成テキストをプロジェクト配下へ保存する。
/// @note 改修前後の比較用にタイムスタンプ付きで蓄積し、Git 対象外の Artifacts へ置く。
bool SaveRenderGraphPlan(const std::string& text, std::string& outPath)
{
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (projectRoot.empty()) {
        return false;
    }

    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::path(projectRoot) / "Artifacts" / "RenderGraph";
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return false;
    }

    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);

    const std::filesystem::path file = dir / ("plan-" + std::string(stamp) + ".txt");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << text;
    if (!out) {
        return false;
    }

    outPath = file.string();
    return true;
}

}

namespace {

/// @note 三角形数などの桁数を比較しやすいよう、整数に 3 桁区切りを付ける。
const char* FormatAnalysisCount(std::uint64_t value, char (&buffer)[32])
{
    char digits[24];
    std::snprintf(digits, sizeof(digits), "%llu", static_cast<unsigned long long>(value));
    const std::size_t length = std::strlen(digits);
    std::size_t out = 0;
    for (std::size_t i = 0; i < length; ++i) {
        if (i > 0 && (length - i) % 3 == 0) {
            buffer[out++] = ',';
        }
        buffer[out++] = digits[i];
    }
    buffer[out] = '\0';
    return buffer;
}

/// @note RenderSystem の viewId は UI 描画先に 1 を足した値。0 は UI 描画先なし。
const char* RenderStatsViewName(std::uint64_t viewId)
{
    switch (viewId) {
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::GameViewport) + 1:
        return "Game View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::SceneViewport) + 1:
        return "Scene View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::CanvasEditor) + 1:
        return "Canvas Editor";
    default:
        return "Render View";
    }
}

/// @brief DrawCall / ポリゴン / カリングの統計を表示する。
/// @note 左右 2 列: 縦 1 列だとスクロールが要り、下の GPU パス表が押し出されていた。
void DrawAnalysisRenderStats(const renderer::RenderDebugOverlay::RenderStats& stats)
{
    struct Item {
        const char*   label; ///< 項目の表示名。
        std::uint64_t value; ///< 項目の値。
        bool          percent;   ///< 描画対象オブジェクト数に対する割合を添えるか
        bool          enabled = true; ///< 選択できるなら true。
        const char*   tooltip = nullptr; ///< ホバー時の説明。なければ null。
    };
    const auto count = [](long long v) { return static_cast<std::uint64_t>((std::max)(0LL, v)); };
    const bool visibilityComplete=stats.gpuVisibilityUnknownObjects==0;
    const long long rendered=stats.KnownVisibleObjects();

    const Item geometry[] = {
        { "Draw calls",          count(stats.drawCalls),                                  false },
        { "Triangles",           count(stats.triangleCount),                              false },
        { "Vertices",            count(stats.vertexCount),                                false },
        { "Skinning vertices",   static_cast<std::uint64_t>(stats.skinningVertexCount),   false },
        { "Skinning dispatches", static_cast<std::uint64_t>(stats.skinningDispatchCount), false },
        { "Skinning palette bytes", stats.skinningPaletteUploadBytes, false },
        { "Skinning palette uploads", static_cast<std::uint64_t>(stats.skinningPaletteUploads), false },
        // シャドウマップは同じジオメトリを光源視点で描き直す別コスト。カメラ統計に混ぜない。
        { "Shadow draw calls",   count(stats.shadowDrawCalls),                            false },
        { "Shadow triangles",    count(stats.shadowTriangleCount),                        false },
        // 束ねで «減った» 数なので、上の 2 つの draw calls は既に減った後の値。
        /// @see Docs/design/gpu-instancing.md
        { "Instanced batches",   count(stats.instancedBatches),                           false },
        { "Draws saved",         count(stats.instancedDrawsSaved),                        false },
    };
    const Item culling[] = {
        { "Objects (pre-cull)",  count(stats.totalObjects),      false },
        { visibilityComplete ? "Rendered" : "Known visible", count(rendered), true },
        { "GPU visibility unknown", count(stats.gpuVisibilityUnknownObjects), false, true,
            "GPU culling results are not read back." },
        { "Frustum culled (CPU)", count(stats.frustumCulled), true, stats.frustumCullingEnabled,
            "Includes CPU estimates for some GPU batches." },
        { "Occlusion culled (CPU)", count(stats.occlusionCulled), true, stats.occlusionCullingEnabled },
        { "Distance culled",     count(stats.distanceCulled),    true  },
        { "Small object culled", count(stats.smallObjectCulled), true  },
    };
    constexpr std::size_t kGeometryCount = sizeof(geometry) / sizeof(geometry[0]);
    constexpr std::size_t kCullingCount  = sizeof(culling) / sizeof(culling[0]);

    const auto labelCell = [](const Item& item) {
        ImGui::TextUnformatted(item.label);
        if (item.tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", item.tooltip);
        }
    };
    const double totalObjects = static_cast<double>((std::max)(1, stats.totalObjects));
    const auto valueCell = [&](const Item& item) {
        if (!item.enabled) {
            AnalysisTextRight("Off");
            return;
        }
        char number[32];
        char text[64];
        FormatAnalysisCount(item.value, number);
        if (item.percent && stats.totalObjects > 0) {
            std::snprintf(text, sizeof(text), "%s  (%.0f%%)", number, static_cast<double>(item.value) * 100.0 / totalObjects);
        } else {
            std::snprintf(text, sizeof(text), "%s", number);
        }
        AnalysisTextRight(text);
    };

    constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuterH |
                                       ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
    const bool wide = ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 30.0f;
    if (wide) {
        if (!ImGui::BeginTable("RenderStats##Analysis", 4, kFlags)) {
            return;
        }
        ImGui::TableSetupColumn("Geometry", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("##geometryValue", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Culling", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("##cullingValue", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (std::size_t r = 0; r < (std::max)(kGeometryCount, kCullingCount); ++r) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (r < kGeometryCount) {
                labelCell(geometry[r]);
            }
            ImGui::TableNextColumn();
            if (r < kGeometryCount) {
                valueCell(geometry[r]);
            }
            ImGui::TableNextColumn();
            if (r < kCullingCount) {
                labelCell(culling[r]);
            }
            ImGui::TableNextColumn();
            if (r < kCullingCount) {
                valueCell(culling[r]);
            }
        }
    } else {
        if (!ImGui::BeginTable("RenderStats##Analysis", 2, kFlags)) {
            return;
        }
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        const auto section = [&](const char* title, const Item* items, std::size_t n) {
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", title);
            ImGui::TableNextColumn();
            for (std::size_t i = 0; i < n; ++i) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                labelCell(items[i]);
                ImGui::TableNextColumn();
                valueCell(items[i]);
            }
        };
        section("Geometry", geometry, kGeometryCount);
        section("Culling", culling, kCullingCount);
    }
    ImGui::EndTable();
}

enum class AnalysisPassCol : int { Name, Gpu, Share, Source, Age, View, Status, Avg, Peak, Count };

void DrawGpuMetadata(const renderer::GpuProfilerViewMetadata& view, uint64_t physicalSerial, uint64_t deviceEpoch, bool physicalAvailable = true)
{
    if (physicalAvailable) ImGui::Text("Application %llu / physical %llu / device epoch %llu / view %llu",
        static_cast<unsigned long long>(view.applicationFrameSerial), static_cast<unsigned long long>(physicalSerial),
        static_cast<unsigned long long>(deviceEpoch), static_cast<unsigned long long>(view.viewId));
    else {
        ImGui::Text("Application %llu / view %llu", static_cast<unsigned long long>(view.applicationFrameSerial), static_cast<unsigned long long>(view.viewId));
    }
    ImGui::Text("Scene %llu / plan %llu / resource %llu / output %u:%u / %ux%u",
        static_cast<unsigned long long>(view.sceneGeneration), static_cast<unsigned long long>(view.planGeneration),
        static_cast<unsigned long long>(view.resourceEpoch), view.outputId, view.outputGeneration, view.width, view.height);
}

/// @note CPU パスにはビュー出自がないため、遅延 GPU 区間とは別表で表示する。
void DrawAnalysisGpuPasses(ProfilerViewState& st, const renderer::RenderDebugOverlay::Snapshot& snap, uint64_t cpuSerial)
{
    const auto& gpu = snap.gpuProfiler;
    const auto summary = detail::SummarizeGpuDisplay(gpu, cpuSerial);
    const float fontH = ImGui::GetFontSize();
    ImGui::BeginChild("##gpuCaptureSummary", {0.0f, fontH * 15.0f});
    ImGui::TextDisabled("Live values; sort refresh 100 ms. Retained rows expire after 120 application frames.");
    if (!profiler::Profiler::IsEnabled()) {
        ImGui::TextDisabled("Recording stopped; displaying retained captures.");
    }
    if (st.gpuRows.Limited()) {
        ImGui::TextDisabled("Display row limit reached (512 rows / 1 MiB); some rows omitted.");
    }
    if (st.renderHistory.budgetLimited) {
        ImGui::TextDisabled("GPU history reduced or skipped to its 2 MiB derived budget.");
    }
    ImGui::TextDisabled("CPU application frame %llu; CPU/GPU observations are not joined.", static_cast<unsigned long long>(cpuSerial));
    if (!gpu.supported) {
        ImGui::TextDisabled("GPU timestamps unsupported.");
    } else if (!gpu.available) {
        ImGui::TextDisabled("GPU sample unavailable; waiting for completion.");
    } else {
        ImGui::Text("GPU pass capture %s / %u recorded / %u dropped", summary.partial ? "partial" : "complete", gpu.recordedPassCount, gpu.droppedPassCount);
    }
    ImGui::TextDisabled("Current view context");
    DrawGpuMetadata(snap.gpuCurrentView, 0, 0, false);
    if (gpu.available) ImGui::Text("Completed GPU physical frame %llu / device epoch %llu",
        static_cast<unsigned long long>(gpu.physicalFrameSerial), static_cast<unsigned long long>(gpu.deviceEpoch));
    if (summary.totalAvailable) {
        ImGui::Text("GPU frame total %.3f ms", summary.totalMs);
    } else {
        ImGui::TextDisabled("GPU frame total unavailable.");
    }
    ImGui::TextDisabled("Measured pass sums may omit work or overlap; they do not measure the GPU frame total.");
    ImGui::TextDisabled("Same-name intervals with identical source metadata are summed; Avg/Peak use those per-source sums.");
    if (!gpu.preparationGpuTimeAvailable) {
        ImGui::TextDisabled("AS preparation GPU time unavailable.");
    }
    if (!gpu.perQueueGpuTimeAvailable) {
        ImGui::TextDisabled("Per-queue GPU totals unavailable.");
    }
    ImGui::EndChild();

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##renderPassFilter", "Filter passes...", st.renderingFilter.passFilter, sizeof(st.renderingFilter.passFilter));
    struct PassRow {
        detail::GpuPassGroup group; ///< GPU パスの集計。
        std::string key; ///< パスの識別キー。
        std::string rowKey; ///< 表の行の識別キー。
        double avgMs = 0.0; ///< 平均 GPU 時間 [ms]。
        double peakMs = 0.0; ///< 最大 GPU 時間 [ms]。
        bool hasHistory = false; ///< 履歴があるなら true。
        size_t partialHistoryCount = 0; ///< 履歴が欠けているフレーム数。
        bool retained = false; ///< 直近のフレームに出なかったが表示を保持しているなら true。
        uint64_t lastSeenFrame = 0; ///< 最後に観測したフレームの通し番号。
    };
    std::vector<PassRow> rows;
    const std::string filter(st.renderingFilter.passFilter);
    const double passSumMs = summary.passSumMs;
    double shownMs = 0.0;
    for (const auto& entry : st.gpuRows.Rows()) {
        const auto& value = entry.value;
        const auto& pass = value.source;
        if (!filter.empty() && !util::StringUtils::ContainsCI(pass.name, filter)) {
            continue;
        }
        PassRow row;
        row.group = {&pass, value.intervalCount, value.measuredIntervals, value.gpuMs, value.available, value.partial};
        row.key = value.seriesKey;
        row.rowKey = value.key;
        row.retained = !entry.present;
        row.lastSeenFrame = entry.lastSeenFrame;
        if (!row.retained && value.available) {
            shownMs += value.gpuMs;
        }
        if (const auto history = st.renderHistory.passGpuMs.find(row.key); history != st.renderHistory.passGpuMs.end() && !history->second.empty()) {
            row.hasHistory = true;
            for (const auto& sample : history->second) {
                row.avgMs += sample.ms;
                row.peakMs = (std::max)(row.peakMs, static_cast<double>(sample.ms));
                if (sample.partial) {
                    ++row.partialHistoryCount;
                }
            }
            row.avgMs /= static_cast<double>(history->second.size());
        }
        rows.push_back(std::move(row));
    }
    const float tableH = (std::max)(fontH * 8.0f, ImGui::GetContentRegionAvail().y - fontH * 12.0f);
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg |
        ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    if (ImGui::BeginTable("GpuPasses##Analysis", static_cast<int>(AnalysisPassCol::Count), FLAGS, {0.0f, tableH})) {
        const ImGuiTableColumnFlags numeric = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
        ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, fontH * 12.0f, static_cast<ImGuiID>(AnalysisPassCol::Name));
        ImGui::TableSetupColumn("GPU sum ms", numeric | ImGuiTableColumnFlags_DefaultSort, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Gpu));
        ImGui::TableSetupColumn("% Pass Sum", numeric, fontH * 6.0f, static_cast<ImGuiID>(AnalysisPassCol::Share));
        ImGui::TableSetupColumn("Source frame", numeric, fontH * 7.0f, static_cast<ImGuiID>(AnalysisPassCol::Source));
        ImGui::TableSetupColumn("Age", numeric, fontH * 3.0f, static_cast<ImGuiID>(AnalysisPassCol::Age));
        ImGui::TableSetupColumn("View", numeric, fontH * 4.0f, static_cast<ImGuiID>(AnalysisPassCol::View));
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, fontH * 8.0f, static_cast<ImGuiID>(AnalysisPassCol::Status));
        ImGui::TableSetupColumn("Avg sum ms", numeric, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Avg));
        ImGui::TableSetupColumn("Peak sum ms", numeric, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Peak));
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        if (auto* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
            const auto column = static_cast<AnalysisPassCol>(specs->Specs[0].ColumnUserID);
            const bool descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
            const auto value = [&](const PassRow& row) -> double {
                const auto& pass = *row.group.source;
                switch (column) {
                case AnalysisPassCol::Gpu:
                case AnalysisPassCol::Share:
                    return row.group.available ? row.group.gpuMs : -1.0;
                case AnalysisPassCol::Source:
                    return static_cast<double>(pass.metadata.applicationFrameSerial);
                case AnalysisPassCol::Age:
                    return row.group.available && pass.metadata.applicationFrameSerial != 0 && cpuSerial >= pass.metadata.applicationFrameSerial ? static_cast<double>(cpuSerial - pass.metadata.applicationFrameSerial) : -1.0;
                case AnalysisPassCol::View:
                    return static_cast<double>(pass.metadata.viewId);
                case AnalysisPassCol::Status:
                    return row.retained ? -1.0 : row.group.available ? row.group.partial ? 0.5 : 1.0
                                                                     : 0.0;
                case AnalysisPassCol::Avg:
                    return row.hasHistory ? row.avgMs : -1.0;
                case AnalysisPassCol::Peak:
                    return row.hasHistory ? row.peakMs : -1.0;
                default:
                    return 0.0;
                }
            };
            st.gpuOrder.Apply(rows, [](const PassRow& row) -> const std::string& { return row.rowKey; }, [&](const PassRow& a, const PassRow& b) {
                const int comparison = column == AnalysisPassCol::Name ? a.group.source->name.compare(b.group.source->name) :
                    value(a) < value(b) ? -1 : value(a) > value(b) ? 1 : 0;
                return descending ? comparison > 0 : comparison < 0;
            }, static_cast<int>(column) * 2 + static_cast<int>(descending), ImGui::GetTime() * 1000.0, specs->SpecsDirty);
            specs->SpecsDirty = false;
        }
        for (const auto& row : rows) {
            const auto& pass = *row.group.source;
            const bool available = row.group.available;
            const std::string label = pass.name + " (" + std::to_string(row.group.measuredIntervals) + "/"
                + std::to_string(row.group.intervalCount) + " intervals)###pass";
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(row.rowKey.c_str());
            if (ImGui::Selectable(label.c_str(), st.renderHistory.selectedPass == row.key, ImGuiSelectableFlags_SpanAllColumns)) {
                st.renderHistory.selectedPass = st.renderHistory.selectedPass == row.key ? std::string{} : row.key;
                st.renderHistory.selectedPassLabel = pass.name + " / same-name interval sum";
                st.renderHistory.autoFit = true;
            }
            ImGui::PopID();
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                DrawGpuMetadata(pass.metadata, pass.physicalFrameSerial, pass.deviceEpoch);
                ImGui::Text("Sum of %zu / %zu measured intervals; history contains %zu partial capture sums.",
                    row.group.measuredIntervals, row.group.intervalCount, row.partialHistoryCount);
                ImGui::Text("Last new observation at CPU frame %llu / age %llu frames%s",
                    static_cast<unsigned long long>(row.lastSeenFrame), static_cast<unsigned long long>(cpuSerial - row.lastSeenFrame),
                    row.retained ? " / retained; no new observation" : "");
                ImGui::TextUnformatted("Separate GPU observation; no strict CPU/GPU join.");
                ImGui::EndTooltip();
            }
            ImGui::TableNextColumn();
            if (available && row.retained) {
                ImGui::TextDisabled("%.3f last", row.group.gpuMs);
            } else if (available) {
                AnalysisCellMs(row.group.gpuMs);
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            if (!row.retained && available && summary.passSumAvailable && passSumMs > 0.0) {
                AnalysisShareBar(row.group.gpuMs, passSumMs, IM_COL32(255, 170, 50, 255));
            } else {
                ImGui::TextDisabled("n/a");
            }
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(pass.metadata.applicationFrameSerial));
            ImGui::TableNextColumn();
            if (available && pass.metadata.applicationFrameSerial != 0 && cpuSerial >= pass.metadata.applicationFrameSerial) {
                ImGui::Text("%llu", static_cast<unsigned long long>(cpuSerial - pass.metadata.applicationFrameSerial));
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(pass.metadata.viewId));
            ImGui::TableNextColumn();
            if (row.retained) {
                ImGui::TextDisabled("retained / %llu frames", static_cast<unsigned long long>(cpuSerial - row.lastSeenFrame));
            } else if (!available) {
                ImGui::TextDisabled("unavailable");
            } else {
                const auto& current = snap.gpuCurrentView;
                auto expected = current;
                expected.applicationFrameSerial = pass.metadata.applicationFrameSerial;
                const bool compatible = pass.metadata.planGeneration != 0 && pass.metadata.applicationFrameSerial <= current.applicationFrameSerial && pass.metadata == expected;
                ImGui::Text("%s%s", compatible ? "view compatible" : "other context", row.group.partial ? " / partial sum" : "");
            }
            ImGui::TableNextColumn();
            if (row.hasHistory) {
                ImGui::Text("%.3f%s", row.avgMs, row.partialHistoryCount != 0 ? " *" : "");
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            if (row.hasHistory) {
                ImGui::Text("%.3f%s", row.peakMs, row.partialHistoryCount != 0 ? " *" : "");
            } else {
                ImGui::TextDisabled("unavailable");
            }
        }
        ImGui::EndTable();
    }
    if (summary.passSumAvailable) ImGui::TextDisabled("Measured Pass Sum %.3f ms%s / shown %.3f ms / %zu measured / %zu unavailable intervals",
        passSumMs, summary.partial ? " (partial)" : "", shownMs, summary.measuredIntervals, summary.unavailableIntervals);
    else {
        ImGui::TextDisabled("Pass Sum unavailable.");
    }
    ImGui::TextDisabled("* Avg/Peak includes partial capture sums; hover the pass for its partial sample count.");
    ImGui::BeginChild("##gpuHistoryRegion", {0.0f, fontH * 8.0f});
    if (const auto history = st.renderHistory.passGpuMs.find(st.renderHistory.selectedPass);
        history != st.renderHistory.passGpuMs.end() && !history->second.empty()) {
        std::vector<float> values;
        values.reserve(history->second.size());
        double sum = 0.0;
        float peak = 0.0f;
        size_t partialSamples = 0;
        const auto plotSamples = detail::BuildGpuObservationPlot(history->second, st.renderHistory.observedFrames);
        for (const auto& sample : plotSamples) {
            values.push_back(sample.ms);
        }
        for (const auto& sample : history->second) {
            sum += sample.ms;
            peak = (std::max)(peak, sample.ms);
            if (sample.partial) {
                ++partialSamples;
            }
        }
        ImGui::Text("%s / %zu distinct GPU samples", st.renderHistory.selectedPassLabel.c_str(), history->second.size());
        ImGui::TextDisabled("Gaps mark captures without a new GPU measurement; retained values are not plotted as new samples.");
        if (partialSamples != 0) {
            ImGui::TextDisabled("History includes %zu partial capture sums; missing intervals are not filled with zero.", partialSamples);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("last measured %.3f  avg %.3f  peak %.3f ms", static_cast<double>(history->second.back().ms),
                             sum / static_cast<double>(history->second.size()), static_cast<double>(peak));
        ImGui::SameLine();
        if (ImGui::SmallButton("x##renderGraphClose")) {
            st.renderHistory.selectedPass.clear();
            st.renderHistory.autoFit = true;
        }
        DrawAnalysisHistoryPlot("##renderHistory", st.renderHistory.selectedPassLabel.c_str(), "ms", values,
                                {-FLT_MIN, fontH * 4.0f}, st.renderHistory.autoFit, &plotSamples);
    } else {
        if (!st.renderHistory.selectedPass.empty()) {
            ImGui::TextDisabled("Selected GPU series expired or has no measured history: %s", st.renderHistory.selectedPassLabel.c_str());
            if (ImGui::SmallButton("Clear selection##expiredGpu")) {
                st.renderHistory.selectedPass.clear();
            }
        } else {
            ImGui::TextDisabled("Select a GPU pass with retained measurements to plot its history.");
        }
    }
    ImGui::EndChild();
    if (ImGui::CollapsingHeader("CPU passes / separate observation")) {
        ImGui::TextDisabled("CPU view metadata unavailable; same-named GPU rows do not identify this CPU observation.");
        if (st.cpuPassRows.Limited()) {
            ImGui::TextDisabled("CPU pass display limited to 128 rows / 256 KiB.");
        }
        if (ImGui::BeginTable("CpuPasses##Analysis", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY,
            {0.0f, fontH * 8.0f})) {
            ImGui::TableSetupColumn("Pass");
            ImGui::TableSetupColumn("CPU ms");
            ImGui::TableSetupColumn("Observation");
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            for (const auto& entry : st.cpuPassRows.Rows()) {
                const auto& row = entry.value;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.name.c_str());
                ImGui::TableNextColumn();
                if (!row.totalAvailable) {
                    ImGui::TextDisabled("unavailable");
                } else if (!entry.present) {
                    ImGui::TextDisabled("%.3f last", row.totalMs);
                } else {
                    AnalysisCellMs(row.totalMs);
                }
                ImGui::TableNextColumn();
                if (entry.present) {
                    ImGui::TextDisabled("%s", row.totalAvailable ? "measured" : "unavailable");
                } else {
                    ImGui::TextDisabled("missing / %llu frames", static_cast<unsigned long long>(cpuSerial - entry.lastSeenFrame));
                }
            }
            ImGui::EndTable();
        }
    }
}


}

void DrawPerformanceRendering(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    auto& history = store.Performance();
    bool recording = profiler::Profiler::IsEnabled();
    if (ImGui::Checkbox("Record", &recording)) {
        OpArgs args;
        args.Set("recording", recording);
        InvokeOperator(ctx, "profiler.performance.set_recording", args);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Freeze", &history.frozen) && !history.frozen && !history.frames.empty()) {
        history.selected = history.frames.back();
    }
    ImGui::SameLine();
    if (ImGui::Button("Capture") && !history.frames.empty()) {
        history.selected = history.frames.back();
        history.frozen = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        store.ClearPerformance();
        st.profTree = {};
        st.profHistory = {};
        st.renderHistory = {};
        st.treeSource.reset();
        ClearDisplayRows(st);
        return;
    }
    if (!history.frames.empty()) {
        int index = static_cast<int>(history.frames.size() - 1);
        for (size_t i = 0; i < history.frames.size(); ++i) if (history.frames[i] == history.selected) index = static_cast<int>(i);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        if (ImGui::SliderInt("Captured frame", &index, 0, static_cast<int>(history.frames.size() - 1))) {
            history.selected = history.frames[static_cast<size_t>(index)];
            history.frozen = true;
        }
    }
    SyncPerformanceView(st, store);
    SyncRenderingView(st, store);
    if (history.budgetBlocked) {
        ImGui::TextDisabled("History paused: retained snapshot budget reached.");
    }
    if (!history.selected) {
        ImGui::TextDisabled("No completed Performance capture.");
        return;
    }
    const auto selected = history.selected;
    const auto& snap = selected->rendering;
    const int targetFps = ctx.projectSettings.app.targetFps > 0 ? ctx.projectSettings.app.targetFps : 60;
    const float targetMs = 1000.0f / static_cast<float>(targetFps);
    const float fontH = ImGui::GetFontSize();
    ImGui::Text("Session %llu / application frame %llu", static_cast<unsigned long long>(selected->captureSessionId),
        static_cast<unsigned long long>(selected->applicationFrameSerial));
    ImGui::TextDisabled("CPU budget %.1f ms (%d fps)", targetMs, targetFps);
    DrawSelectedFrameTime(st, store, targetMs, fontH * 3.0f);
    ImGui::Spacing();

    if (snap.width != 0 && snap.height != 0) {
        const auto& view = snap.gpuCurrentView;
        ImGui::TextDisabled("Render stats: %s / application frame %llu", RenderStatsViewName(view.viewId),
            static_cast<unsigned long long>(view.applicationFrameSerial));
        DrawAnalysisRenderStats(snap.renderStats);
    } else {
        ImGui::TextDisabled("No render stats captured.");
    }

    // Profiler タブは CPU スコープのみ表示するため、GPU 負荷のボトルネックはここで可視化する。
    ImGui::Spacing();
    ImGui::SeparatorText("GPU passes");
    DrawAnalysisGpuPasses(st, snap, selected->applicationFrameSerial);

    // 画像から判別できない実行順・カリング・エイリアス割り当ての変更を、テキスト差分で比較できるようにする。
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Render graph plan")) {
        if (snap.planDescription.empty()) {
            ImGui::TextDisabled("(まだ Plan が走っていません)");
        } else {
            if (ImGui::Button("Copy##renderPlan")) {
                ImGui::SetClipboardText(snap.planDescription.c_str());
                Toast::Success("Copied the render graph plan to the clipboard");
            }
            ImGui::SameLine();
            if (ImGui::Button("Save##renderPlan")) {
                std::string savedPath;
                if (SaveRenderGraphPlan(snap.planDescription, savedPath)) {
                    Toast::Success("Saved the render graph plan to " + savedPath);
                } else {
                    Toast::Error("Failed to save the render graph plan");
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "パス構成が変わったフレームだけ更新されます (計測値は含みません)。\n"
                    "Save は <Project>/Artifacts/RenderGraph/plan-<日時>.txt へ追加保存します。\n"
                    "改修の前後で 1 回ずつ撮って差分を見ると、実行順やエイリアスの\n"
                    "変化だけを取り出せます。");
            }

            // 読み取り専用の入力欄: 差分箇所だけ範囲選択してコピーしたいため。TextUnformatted は全文コピーしかできない。
            constexpr size_t PREVIEW_LIMIT = 1024 * 1024;
            const size_t previewSize = (std::min)(snap.planDescription.size(), PREVIEW_LIMIT);
            if (st.renderPlanText.size() != previewSize || snap.planDescription.compare(0, previewSize, st.renderPlanText) != 0) {
                st.renderPlanText.assign(snap.planDescription, 0, previewSize);
            }
            if (previewSize != snap.planDescription.size()) {
                ImGui::TextDisabled("Preview limited to 1 MiB; Copy and Save retain the complete owned plan.");
            }
            ImGui::InputTextMultiline("##renderPlanText", st.renderPlanText.data(), st.renderPlanText.size() + 1,
                                      { -FLT_MIN, fontH * 16.0f }, ImGuiInputTextFlags_ReadOnly);
        }
    }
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

void RegisterProfilerViewOperators(OperatorRegistry& registry)
{
    for (const bool memory : {false, true}) {
        for (const bool configure : {false, true}) {
            EditorOperator op;
            op.id = std::string(memory ? "profiler.memory.view." : "profiler.performance.view.")
                + (configure ? "configure" : "inspect");
            op.label = op.id;
            op.category = "Profiler";
            op.kind = configure ? OpKind::Action : OpKind::Query;
            op.desc = memory ? "タグ、フィルター、履歴チャートの軸設定を扱う。"
                             : "カテゴリ、表示形式、履歴とスパイク検出の設定を扱う。";
            if (configure && memory) {
                op.params = {
                    {"search", OpParamType::String, "Tag filter", false, {}},
                    {"tag", OpParamType::String, "Graph tag", false, {}},
                    {"autoFit", OpParamType::Bool, "Fit the graph automatically", false, {}},
                    {"xMin", OpParamType::Float, "Lower sample index", false, {}},
                    {"xMax", OpParamType::Float, "Upper sample index", false, {}},
                    {"yMin", OpParamType::Float, "Lower MB bound", false, {}},
                    {"yMax", OpParamType::Float, "Upper MB bound", false, {}}
                };
            } else if (configure) {
                op.params = {
                    {"search", OpParamType::String, "CPU scope filter", false, {}},
                    {"category", OpParamType::String, "Profiler category", false, {}},
                    {"minMs", OpParamType::Float, "Minimum scope duration", false, {}},
                    {"flat", OpParamType::Bool, "Flat view", false, {}},
                    {"historyFrames", OpParamType::Int, "History plot size", false, {}},
                    {"catchSpikes", OpParamType::Bool, "Detect frame spikes", false, {}},
                    {"spikeThresholdMs", OpParamType::Float, "Spike duration threshold", false, {}}
                };
            }
            op.exec = [memory, configure](OpContext& opContext, const OpArgs& args) {
                ProfilerViewState& st = *opContext.ctx.profilerView;
                auto* filter = memory ? st.memoryFilter.tagFilter : st.profilerFilter.nameFilter;
                const size_t capacity = memory ? sizeof(st.memoryFilter.tagFilter) : sizeof(st.profilerFilter.nameFilter);
                if (configure) {
                    const auto search = args.GetString("search");
                    if (search.size() >= capacity || search.find('\0') != std::string::npos) {
                        return OpResult::Err("BAD_ARG", "search");
                    }
                    if (memory) {
                        const auto tag = args.GetString("tag", st.memHistory.selectedTag);
                        if (args.Has("tag") && !tag.empty() && !st.memHistory.tagUsedMB.contains(tag)) {
                            return OpResult::Err("BAD_ARG", "tag");
                        }
                        const bool axis = args.Has("xMin") || args.Has("xMax") || args.Has("yMin") || args.Has("yMax");
                        const float xMin = args.GetFloat("xMin");
                        const float xMax = args.GetFloat("xMax");
                        const float yMin = args.GetFloat("yMin");
                        const float yMax = args.GetFloat("yMax");
                        // 手動の表示範囲は両軸を指定し、自動調整と同時には適用しない。
                        if (axis) {
                            const bool hasBothAxes = args.Has("xMin") && args.Has("xMax") && args.Has("yMin") && args.Has("yMax");
                            if (!hasBothAxes || args.GetBool("autoFit")) {
                                return OpResult::Err("BAD_ARG", "xMin/xMax/yMin/yMax");
                            }
                            const bool finiteLimits = std::isfinite(xMin) && std::isfinite(xMax)
                                && std::isfinite(yMin) && std::isfinite(yMax);
                            if (!finiteLimits || xMax - xMin < 1 || yMin < 0 || yMin >= yMax) {
                                return OpResult::Err("BAD_ARG", "xMin/xMax/yMin/yMax");
                            }
                        }

                        const bool autoFit = args.GetBool("autoFit", tag != st.memHistory.selectedTag || st.memHistory.autoFit);
                        st.memHistory.selectedTag = tag;
                        st.memHistory.autoFit = !axis && autoFit;
                        if (st.memHistory.autoFit) {
                            st.memHistory.applyLimits = false;
                        }
                        if (axis) {
                            st.memHistory.limits.emplace(xMin, xMax, yMin, yMax);
                            st.memHistory.applyLimits = true;
                        }
                    } else {
                        const auto category = args.GetString("category", k_profilerCategoryNames[st.profilerFilter.categoryFilterIndex]);
                        const auto categoryIt = std::find(std::begin(k_profilerCategoryNames), std::end(k_profilerCategoryNames), category);
                        const int frames = args.GetInt("historyFrames", st.profilerDisplay.historyFrameLimit);
                        const float minMs = args.GetFloat("minMs", st.profilerFilter.minMsFilter);
                        const float threshold = args.GetFloat("spikeThresholdMs", st.profilerDisplay.spikeThresholdMs);
                        if (categoryIt == std::end(k_profilerCategoryNames) || frames < 10 || frames > 240
                            || !std::isfinite(minMs) || minMs < 0 || !(threshold >= 1 && threshold <= 1000)) {
                            return OpResult::Err("BAD_ARG", "category/historyFrames/minMs/spikeThresholdMs");
                        }
                        st.profilerFilter.categoryFilterIndex = static_cast<int>(categoryIt - std::begin(k_profilerCategoryNames));
                        st.profilerFilter.minMsFilter = minMs;
                        if (args.Has("flat")) {
                            st.profilerFilter.flatView = args.GetBool("flat");
                            st.profHistory.autoFit = true;
                        }
                        st.profilerDisplay.historyFrameLimit = frames;
                        st.profilerDisplay.spikeThresholdMs = threshold;
                        st.profilerDisplay.catchSpikes = args.GetBool("catchSpikes", st.profilerDisplay.catchSpikes);
                    }
                    if (args.Has("search")) {
                        std::copy(search.begin(), search.end(), filter);
                        filter[search.size()] = '\0';
                    }
                }
                auto data = OpData::MakeObject();
                data.Set("search", std::string(filter));
                if (memory) {
                    data.Set("tag", st.memHistory.selectedTag);
                    data.Set("autoFit", st.memHistory.autoFit);
                    if (st.memHistory.limits) {
                        const auto& limits = *st.memHistory.limits;
                        data.Set("xMin", limits.X.Min);
                        data.Set("xMax", limits.X.Max);
                        data.Set("yMin", limits.Y.Min);
                        data.Set("yMax", limits.Y.Max);
                    }
                } else {
                    data.Set("category", k_profilerCategoryNames[st.profilerFilter.categoryFilterIndex]);
                    data.Set("minMs", st.profilerFilter.minMsFilter);
                    data.Set("flat", st.profilerFilter.flatView);
                    data.Set("historyFrames", st.profilerDisplay.historyFrameLimit);
                    data.Set("catchSpikes", st.profilerDisplay.catchSpikes);
                    data.Set("spikeThresholdMs", st.profilerDisplay.spikeThresholdMs);
                }
                return OpResult::Data(std::move(data));
            };
            registry.Register(std::move(op));
        }
    }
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

}
