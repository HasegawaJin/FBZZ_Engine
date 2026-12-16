/// @file    AnalysisPanel_ProfTree.cpp
/// @brief   Profiler の CPU 履歴を表示用のツリーと系列へ投影する (経路 hash・ツリー構築・履歴の保持)。
/// @author  Hasegawa Jin
/// @date    2026-12-08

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

} // namespace fbzz::editor
