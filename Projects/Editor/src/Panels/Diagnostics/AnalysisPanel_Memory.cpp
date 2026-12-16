/// @file    AnalysisPanel_Memory.cpp
/// @brief   Memory タブ (タグ別使用量・生存リソース・リーク差分・Console 問題の報告) の描画。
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
#include <Editor/UI/Localization.hpp>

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
        ImGui::SetTooltip(LOCT("A list of live resources folded by origin (all items) + the diff from the baseline +\n"
                               "the diff of the latest Play->Stop + Console warnings and errors, into one text.\n"
                               "You can paste and share it as is."));
    }
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(LOCT("On the Console side, Copy Visible / Copy Selected in the Console panel also work."));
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
            ImGui::SetTooltip(LOCT("It is not a leak if last cycle settles to 0.\n"
                                   "Things that grow only once on the first Play (Textures().Load / Shaders().Load /\n"
                                   ".mat resolve cache) do not grow from the second round trip on.\n"
                                   "Bytes fluctuate when RTs are recreated (viewport size),\n"
                                   "so judge leaks by the count."));
        }
        DrawLeakReportSummary(st.leakDiff.session);
        DrawLeakRows(st.leakDiff.session, "LeakDiffSession##Analysis");
    }
}

} // namespace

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

} // namespace fbzz::editor
