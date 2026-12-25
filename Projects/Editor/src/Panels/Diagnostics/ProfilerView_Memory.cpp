/// @file    ProfilerView_Memory.cpp
/// @brief   メモリタブ (増え続けているリソースの判定・発生位置の一覧・使用量の推移) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <UI/PanelToolbar.hpp>
#include <Editor/Diagnostics/Logging/ConsoleSink.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Script/Authoring/SourceOpen.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Core/Memory/MemorySystem.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr double LEDGER_REFRESH_MS = 500.0; ///< リソース台帳を集計し直す間隔 [ms]。
constexpr std::size_t MAX_CONSOLE_LINES = 200; ///< 報告へ添える警告・エラーの行数の上限。

/// @brief メモリの状態を 1 文にまとめたもの。
struct MemoryVerdict {
    std::string title; ///< 結論。
    std::string next; ///< 次に何をすればよいか。
    ThemeColor color = ThemeColor::TextMuted; ///< 結論の色。
};

std::string FormatBytes(std::size_t bytes)
{
    constexpr double KILO = 1024.0;
    constexpr double MEGA = KILO * 1024.0;
    const double value = static_cast<double>(bytes);
    char text[32];
    if (value >= MEGA) {
        std::snprintf(text, sizeof(text), "%.1f MB", value / MEGA);
    } else if (value >= KILO) {
        std::snprintf(text, sizeof(text), "%.1f KB", value / KILO);
    } else {
        std::snprintf(text, sizeof(text), "%zu B", bytes);
    }
    return text;
}

std::string FormatBytesDelta(std::ptrdiff_t bytes)
{
    const std::size_t magnitude = static_cast<std::size_t>(bytes < 0 ? -bytes : bytes);
    return (bytes < 0 ? "-" : "+") + FormatBytes(magnitude);
}

/// @brief Console の警告とエラーを、報告へ添える文にする。
/// @note «残っているリソース» と «そのとき出ていた警告» が揃って、初めて原因を相談できる。
std::string FormatConsoleProblems(const ConsoleSink* sink)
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
    std::string text = "\n-- console (warnings & errors) --\n";
    if (problems.empty()) {
        return text + "(none)\n";
    }

    // 古い方を落とす。原因を調べる手がかりは、後に出た行にあることが多いため。
    const std::size_t begin = problems.size() > MAX_CONSOLE_LINES ? problems.size() - MAX_CONSOLE_LINES : 0;
    if (begin > 0) {
        text += "(older " + std::to_string(begin) + " lines omitted)\n";
    }
    for (std::size_t index = begin; index < problems.size(); ++index) {
        text += problems[index]->level == core::LogLevel::LOG_ERROR ? "[ERROR] " : "[WARN ] ";
        text += problems[index]->message;
        text += '\n';
    }
    return text;
}

/// @brief リソース台帳を、間隔を空けて集計し直す。
void RefreshLedger(EditorContext& ctx, ResourceLedgerState& ledger)
{
    const double nowMs = ImGui::GetTime() * 1000.0;
    if (nowMs < ledger.nextRefreshMs) {
        return;
    }
    ledger.nextRefreshMs = nowMs + LEDGER_REFRESH_MS;
    ledger.groups = SummarizeLiveResources(*ctx.resources);
    ledger.liveCount = 0;
    ledger.liveBytes = 0;
    for (const MemoryLeakGroup& group : ledger.groups) {
        ledger.liveCount += group.count;
        ledger.liveBytes += group.bytes;
    }
    const MemoryLeakDiff& diff = *ctx.memoryLeakDiff;
    ledger.sinceMark = diff.HasBaseline() ? diff.Compare(*ctx.resources) : MemoryLeakReport{};
    ledger.sinceFirstPlay = diff.HasSessionBaseline() ? diff.CompareSession(*ctx.resources) : MemoryLeakReport{};
}

/// @brief Play の往復で増え続けているかを判定する。
/// @note 本数で判断する。バイト数は、ビューポートの大きさを変えただけでも動くため。
MemoryVerdict JudgeMemory(const MemoryLeakDiff& diff)
{
    char text[256];
    const int cycles = diff.GetCycleCount();
    const long long lastCycle = static_cast<long long>(diff.GetLastCycleCountDelta());
    if (cycles >= 2 && lastCycle > 0) {
        std::snprintf(text, sizeof(text), LOCT("Grows every time you play (+%lld in the last one)"), lastCycle);
        return {text, LOCT("Something is not released when Play stops. The places that grew are listed below."), ThemeColor::Danger};
    }
    if (cycles >= 2) {
        return {LOCT("Does not grow when you play again"), LOCT("Things created only once on the first Play are not a leak."), ThemeColor::Success};
    }

    // 1 往復では、初回だけ作られるキャッシュと、毎回残るリークを区別できない。
    const MemoryLeakReport& pinned = diff.GetPinnedReport();
    if (pinned.valid && pinned.Grew()) {
        std::snprintf(text, sizeof(text), LOCT("The last Play left %lld more resources"), static_cast<long long>(pinned.totalCountDelta));
        return {text, LOCT("Play and stop once more. If it grows again, it is a leak."), ThemeColor::Warning};
    }
    if (pinned.valid) {
        return {LOCT("The last Play left nothing behind"), {}, ThemeColor::Success};
    }
    return {LOCT("Not checked yet"), LOCT("Play and stop the game. What was left behind is checked automatically."), ThemeColor::TextMuted};
}

void DrawMemoryVerdict(EditorContext& ctx, ResourceLedgerState& ledger)
{
    MemoryLeakDiff& diff = *ctx.memoryLeakDiff;
    const MemoryVerdict verdict = JudgeMemory(diff);
    ImGui::TextColored(EditorTheme::Color(verdict.color), "%s", verdict.title.c_str());
    if (!verdict.next.empty()) {
        widgets::WrappedText(verdict.next.c_str());
    }

    if (ImGui::Button(LOC("Mark the current state"))) {
        diff.CaptureBaseline(*ctx.resources, "Manual");
        ledger.view = LeakView::SINCE_MARK;
        ledger.nextRefreshMs = 0.0;
    }
    ImGui::SetItemTooltip("%s", LOCT("Compares everything created from now on with this moment."));
    ImGui::SameLine();
    if (ImGui::Button(LOC("Start counting over"))) {
        diff.ClearBaseline();
        diff.ClearSessionBaseline();
        ledger.nextRefreshMs = 0.0;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Copy report"))) {
        const std::string report = FormatMemoryReport(*ctx.resources, diff) + FormatConsoleProblems(ctx.consoleSink);
        ImGui::SetClipboardText(report.c_str());
        Toast::Success(LOCT("Copied the memory report to the clipboard"));
    }
    ImGui::SetItemTooltip("%s", LOCT("Copies every resource by origin, the differences, and the Console warnings and errors as text."));
}

/// @brief 作られた場所を出し、押すとその行を外部エディターで開く。
void DrawOrigin(const std::string& origin)
{
    const std::size_t colon = origin.find_last_of(':');
    const std::size_t slash = origin.find_last_of("/\\");
    const std::string file = slash == std::string::npos ? origin : origin.substr(slash + 1);
    if (ImGui::TextLink(file.c_str()) && colon != std::string::npos) {
        OpenSourceInExternalEditor(origin.substr(0, colon), std::atoi(origin.c_str() + colon + 1));
    }
    ImGui::SetItemTooltip("%s", origin.c_str());
}

/// @brief 発生位置の一覧の列を用意する。
bool BeginOriginTable(const char* countLabel)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_Resizable;
    const ImVec2 size = ImGui::GetContentRegionAvail();
    if (!ImGui::BeginTable("ResourceOrigins##Analysis", 4, FLAGS, size)) {
        return false;
    }
    const float font = ImGui::GetFontSize();
    ImGui::TableSetupColumn(LOC("Created at"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn(LOC(countLabel), ImGuiTableColumnFlags_WidthFixed, font * 9.0f);
    ImGui::TableSetupColumn(LOC("Memory size"), ImGuiTableColumnFlags_WidthFixed, font * 6.0f);
    ImGui::TableSetupColumn(LOC("Resource kind"), ImGuiTableColumnFlags_WidthFixed | HideWhenNarrow(size.x, 44.0f), font * 11.0f);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    return true;
}

void DrawOriginRow(int id, const std::string& origin, const std::string& count, const std::string& size, const std::string& kind)
{
    ImGui::PushID(id);
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    DrawOrigin(origin);
    ImGui::TableNextColumn();
    TextRight(count.c_str());
    ImGui::TableNextColumn();
    TextRight(size.c_str());
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(kind.c_str());
    ImGui::PopID();
}

void DrawLeakReport(const MemoryLeakReport& report)
{
    if (!report.valid) {
        ImGui::TextDisabled("%s", LOCT("There is nothing to compare with yet."));
        return;
    }
    ImGui::Text(LOCT("Total %+lld resources, %s"), static_cast<long long>(report.totalCountDelta), FormatBytesDelta(report.totalBytesDelta).c_str());
    // 合計が減っているのに一覧は «増えた場所» だけなので、減った側の件数を添えて釣り合いを取る。
    if (!report.shrunkRows.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled(LOCT("(%zu places released resources)"), report.shrunkRows.size());
    }
    if (report.rows.empty()) {
        ImGui::TextDisabled("%s", LOCT("No place grew."));
        return;
    }
    if (!BeginOriginTable("Increase")) {
        return;
    }
    for (std::size_t index = 0; index < report.rows.size(); ++index) {
        const MemoryLeakRow& row = report.rows[index];
        char count[64];
        std::snprintf(count, sizeof(count), "%+lld  (%zu -> %zu)", static_cast<long long>(row.countDelta), row.baseCount, row.nowCount);
        DrawOriginRow(static_cast<int>(index), row.origin, count, FormatBytesDelta(row.bytesDelta), row.allocatorName);
    }
    ImGui::EndTable();
}

void DrawAllResources(const ResourceLedgerState& ledger)
{
    ImGui::Text(LOCT("%zu resources, %s, created at %zu places"), ledger.liveCount, FormatBytes(ledger.liveBytes).c_str(), ledger.groups.size());
    if (!BeginOriginTable("Resource count")) {
        return;
    }
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(ledger.groups.size()));
    while (clipper.Step()) {
        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const MemoryLeakGroup& group = ledger.groups[static_cast<std::size_t>(index)];
            DrawOriginRow(index, group.origin, std::to_string(group.count), FormatBytes(group.bytes), group.allocatorName);
        }
    }
    ImGui::EndTable();
}

void DrawLedger(EditorContext& ctx, ResourceLedgerState& ledger)
{
    static constexpr const char* VIEWS[] = {"Last Play", "Since the first Play", "Since the mark", "Everything now"};
    int view = static_cast<int>(ledger.view);
    if (SegmentedControl(VIEWS, static_cast<int>(std::size(VIEWS)), view)) {
        ledger.view = static_cast<LeakView>(view);
    }
    switch (ledger.view) {
    case LeakView::LAST_PLAY:
        DrawLeakReport(ctx.memoryLeakDiff->GetPinnedReport());
        break;
    case LeakView::SINCE_PLAY:
        DrawLeakReport(ledger.sinceFirstPlay);
        break;
    case LeakView::SINCE_MARK:
        DrawLeakReport(ledger.sinceMark);
        break;
    case LeakView::ALL_RESOURCES:
        DrawAllResources(ledger);
        break;
    }
}

/// @brief 計測しているタグの使用量と推移を出す。
/// @note 台帳へ書いているのは RENDERER だけ。他のタグの 0 を «使っていない» と読まれないよう、推移には出さない。
void DrawUsage(ProfilerViewState& st, const MemoryProfileSnapshot& snapshot)
{
    constexpr std::size_t MEASURED_TAG = static_cast<std::size_t>(core::MemoryTag::RENDERER);
    if (MEASURED_TAG >= snapshot.tags.size()) {
        return;
    }
    const auto& tag = snapshot.tags[MEASURED_TAG];
    KeyValueRow(LOCT("Rendering resources"), FormatBytes(tag.stats.used).c_str());
    KeyValueRow(LOCT("Highest so far"), FormatBytes(tag.stats.peakUsed).c_str());
    KeyValueRow(LOCT("Number of resources"), std::to_string(tag.stats.activeCount).c_str());
    KeyValueRow(LOCT("Per-frame allocator"), (FormatBytes(snapshot.frameAllocator.used) + " / " + FormatBytes(snapshot.frameAllocator.capacity)).c_str());
    ImGui::SetItemTooltip("%s", LOCT("Temporary memory that is emptied every frame: used / available."));

    const auto history = st.memHistory.tagUsedMB.find(tag.name);
    if (history != st.memHistory.tagUsedMB.end() && !history->second.empty()) {
        ImGui::Spacing();
        const std::vector<float> values(history->second.begin(), history->second.end());
        MemoryHistoryPlot("##memoryHistory", LOCT("Rendering resources"), values, {-FLT_MIN, ImGui::GetFontSize() * 7.0f}, st.memHistory);
    }
}

/// @brief 全てのタグの値を、調査用に折りたたんで出す。
void DrawAllTags(ProfilerViewState& st, const MemoryProfileSnapshot& snapshot)
{
    if (!ImGui::CollapsingHeader(LOC("Every memory tag"))) {
        return;
    }
    widgets::NoteText(LOCT("Only RENDERER is measured now. The others stay 0 until their systems record into the tracker."));
    toolbar::SearchField("##memoryTagSearch", "Search tags...", st.tagFilter, sizeof(st.tagFilter));
    if (!ImGui::BeginTable("MemoryTags##Analysis", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter)) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Memory tag"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn(LOC("In use"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn(LOC("Highest"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableHeadersRow();
    for (const auto& tag : snapshot.tags) {
        if (st.tagFilter[0] != '\0' && !util::StringUtils::ContainsCI(tag.name, st.tagFilter)) {
            continue;
        }
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(tag.name.c_str());
        ImGui::TableNextColumn();
        TextRight(FormatBytes(tag.stats.used).c_str());
        ImGui::TableNextColumn();
        TextRight(FormatBytes(tag.stats.peakUsed).c_str());
    }
    ImGui::EndTable();
}

} // namespace

void DrawProfilerMemoryTab(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    if (ctx.resources == nullptr || ctx.memoryLeakDiff == nullptr || ctx.memorySystem == nullptr || !ctx.memorySystem->IsInitialized()) {
        ImGui::TextDisabled("%s", LOCT("Memory is not being tracked."));
        return;
    }
    RefreshLedger(ctx, st.ledger);

    const auto drawLedger = [&](const ImVec2& size) {
        if (ImGui::BeginChild("##ledger", size)) {
            DrawMemoryVerdict(ctx, st.ledger);
            ImGui::Spacing();
            DrawLedger(ctx, st.ledger);
        }
        ImGui::EndChild();
    };
    const auto drawUsage = [&] {
        const auto snapshot = st.memory.selected;
        if (!snapshot) {
            ImGui::TextDisabled("%s", LOCT("No memory history for this frame."));
            return;
        }
        DrawUsage(st, *snapshot);
        ImGui::Spacing();
        DrawAllTags(st, *snapshot);
    };
    MasterDetail(drawLedger, drawUsage);
}

} // namespace fbzz::editor::profilerview
