/// @file    ProfilerView_Scripts.cpp
/// @brief   スクリプトタブ (C# の型・コールバック・実体ごとの時間と、呼び出しの親子) の描画。
/// @author  Hasegawa Jin
/// @date    2026-10-03

#include "ProfilerViewInternal.hpp"

#include <UI/PanelToolbar.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Scripting/ScriptFactory.hpp>

#include <imgui.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr int GROUP_CALLBACK = 1; ///< ScriptViewState::group の «コールバックごと»。
constexpr int GROUP_INSTANCE = 2; ///< ScriptViewState::group の «実体ごと»。
constexpr const char* MODE_IDS[] = {"", "edit", "play"}; ///< 実行モードの絞り込みに使う識別子。

/// @brief スクリプトの表の列。並べ替えの指定にも使う。
enum class ScriptColumn : int {
    NAME,      ///< 型・コールバック・実体の名前。
    PER_FRAME, ///< 1 フレームあたりの時間。
    SELF,      ///< 1 フレームあたりの、子のスクリプトを除く時間。
    PEAK,      ///< 最も重かったフレームでの時間。
    CALLS,     ///< 1 フレームあたりの呼び出し回数。
    PER_CALL,  ///< 1 回あたりの時間。
    SHARE,     ///< スクリプト全体に占める割合。
    COUNT      ///< 列の数。
};

const char* CallbackName(const scene::ScriptProfileDescriptor& descriptor)
{
    const bool named = descriptor.callbackKind != scene::ScriptCallbackKind::UNKNOWN && descriptor.callbackKind != scene::ScriptCallbackKind::EVENT_HANDLER;
    return named ? scene::ScriptProfiler::GetCallbackName(descriptor.callbackKind) : descriptor.callbackLabel.c_str();
}

std::string RowLabel(const scene::ScriptProfileDescriptor& descriptor, int group)
{
    if (group == GROUP_INSTANCE) {
        return descriptor.objectName + "  " + CallbackName(descriptor);
    }
    const std::string type = scene::ScriptFactory::DisplayName(descriptor.typeName);
    return group == GROUP_CALLBACK ? type + "  " + CallbackName(descriptor) : type;
}

/// @brief 画面の入力から、集計の条件を作る。
/// @return シーン世代が数として読めなければ空。
std::optional<ScriptProfileFilter> BuildFilter(const ScriptViewState& view)
{
    ScriptProfileFilter filter;
    filter.name = view.name;
    filter.type = view.type;
    filter.instance = view.instance;
    filter.callback = view.callback;
    filter.mode = MODE_IDS[view.mode];
    std::string typeKey;
    if (!filter.type.empty() && scene::ScriptFactory::ResolveTypeName(filter.type, typeKey)) {
        filter.type = std::move(typeKey);
    }
    if (view.scene[0] != '\0') {
        const char* end = view.scene + std::strlen(view.scene);
        const auto parsed = std::from_chars(view.scene, end, filter.sceneGeneration);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return std::nullopt;
        }
    }
    return filter;
}

/// @brief 選んだフレームまでの、集計に使うフレームを集める。
std::vector<const scene::ScriptProfileSnapshot*> CollectRange(const ScriptHistory& history, int range)
{
    std::vector<const scene::ScriptProfileSnapshot*> frames;
    const auto& selected = *history.selected;
    for (auto frame = history.frames.rbegin(); frame != history.frames.rend() && frames.size() < static_cast<size_t>(range); ++frame) {
        const auto& candidate = **frame;
        if (candidate.captureSessionId == selected.captureSessionId && candidate.applicationFrameSerial <= selected.applicationFrameSerial) {
            frames.push_back(&candidate);
        }
    }
    return frames;
}

/// @brief 細かい絞り込みをポップアップで出す。
void DrawFilterPopup(ScriptViewState& view)
{
    ImGui::PushItemWidth(ImGui::GetFontSize() * 13.0f);
    ImGui::InputText(LOC("Script type"), view.type, sizeof(view.type));
    ImGui::InputText(LOC("Callback name"), view.callback, sizeof(view.callback));
    ImGui::InputText(LOC("Instance ID"), view.instance, sizeof(view.instance));
    ImGui::InputText(LOC("Scene generation"), view.scene, sizeof(view.scene));
    const char* modes[] = {LOCT("Edit and Play"), LOCT("Edit only"), LOCT("Play only")};
    ImGui::Combo(LOC("Run mode"), &view.mode, modes, static_cast<int>(std::size(modes)));
    ImGui::PopItemWidth();
    if (ImGui::Button(LOC("Clear filters"))) {
        view.type[0] = '\0';
        view.callback[0] = '\0';
        view.instance[0] = '\0';
        view.scene[0] = '\0';
        view.mode = 0;
    }
}

int ActiveFilterCount(const ScriptViewState& view)
{
    int count = 0;
    for (const char* text : {view.type, view.callback, view.instance, view.scene}) {
        count += text[0] != '\0' ? 1 : 0;
    }
    return count + (view.mode != 0 ? 1 : 0);
}

void DrawScriptToolbar(ScriptViewState& view)
{
    static constexpr const char* GROUPS[] = {"By type", "By callback", "By instance", "Call tree"};
    int current = view.callTree ? static_cast<int>(std::size(GROUPS)) - 1 : view.group;
    if (SegmentedControl(GROUPS, static_cast<int>(std::size(GROUPS)), current)) {
        view.callTree = current == static_cast<int>(std::size(GROUPS)) - 1;
        view.group = view.callTree ? view.group : current;
    }
    ImGui::SameLine();
    toolbar::SearchField("##scriptSearch", "Search scripts...", view.name, sizeof(view.name), ImGui::GetFontSize() * 14.0f);

    const int active = ActiveFilterCount(view);
    char filterLabel[64];
    if (active > 0) {
        std::snprintf(filterLabel, sizeof(filterLabel), LOCT("Filters (%d)"), active);
    } else {
        std::snprintf(filterLabel, sizeof(filterLabel), "%s", LOCT("Filters"));
    }
    const std::string filterButton = std::string(filterLabel) + "###scriptFilters";
    toolbar::SameLineIfFits(toolbar::ButtonWidth(filterButton.c_str()));
    if (ImGui::Button(filterButton.c_str())) {
        ImGui::OpenPopup("##scriptFilterPopup");
    }
    if (ImGui::BeginPopup("##scriptFilterPopup")) {
        DrawFilterPopup(view);
        ImGui::EndPopup();
    }

    const float width = ImGui::GetFontSize() * 11.0f;
    toolbar::SameLineIfFits(width);
    ImGui::BeginDisabled(view.callTree);
    ImGui::SetNextItemWidth(width);
    ImGui::SliderInt("##scriptRange", &view.range, 1, 240, LOCT("Last %d frames"), ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("%s", LOCT("Averages the recent frames up to the selected one."));
    ImGui::EndDisabled();
}

/// @brief 1 フレームあたりの、子のスクリプトを除く時間 [ms]。集計は範囲の合計で届くので、隣の列と揃えて割る。
double SelfPerFrameMs(const ScriptProfileRow& row)
{
    return row.validFrames > 0 ? row.selfMs / static_cast<double>(row.validFrames) : 0.0;
}

/// @brief 1 フレームあたりの呼び出し回数。
double CallsPerFrame(const ScriptProfileRow& row)
{
    const uint64_t frames = row.validFrames + row.excludedFrames;
    return frames > 0 ? static_cast<double>(row.calls) / static_cast<double>(frames) : 0.0;
}

double ScriptSortValue(const ScriptProfileRow& row, ScriptColumn column)
{
    switch (column) {
    case ScriptColumn::SELF:
        return row.selfAvailable ? SelfPerFrameMs(row) : -1.0;
    case ScriptColumn::PEAK:
        return row.peakFrameMs;
    case ScriptColumn::CALLS:
        return CallsPerFrame(row);
    case ScriptColumn::PER_CALL:
        return row.avgPerCallMs;
    case ScriptColumn::SHARE:
        return row.shareAvailable ? row.share : -1.0;
    default:
        return row.avgPerFrameMs;
    }
}

void SortScriptRows(std::vector<ScriptProfileRow>& rows, int group)
{
    const ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (specs == nullptr || specs->SpecsCount == 0) {
        return;
    }
    const auto column = static_cast<ScriptColumn>(specs->Specs[0].ColumnUserID);
    const bool descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
    std::stable_sort(rows.begin(), rows.end(), [&](const ScriptProfileRow& a, const ScriptProfileRow& b) {
        if (column == ScriptColumn::NAME) {
            const int order = RowLabel(a.descriptor, group).compare(RowLabel(b.descriptor, group));
            return descending ? order > 0 : order < 0;
        }
        return descending ? ScriptSortValue(a, column) > ScriptSortValue(b, column) : ScriptSortValue(a, column) < ScriptSortValue(b, column);
    });
}

bool TargetExists(const EditorContext& ctx, const scene::ScriptProfileDescriptor& descriptor, const scene::ScriptProfileContext& context)
{
    return ctx.activeScene != nullptr && scene::ScriptProfiler::ResolveTarget(*ctx.activeScene, descriptor, context) != nullptr;
}

/// @brief 行を押したときに、型からコールバック、実体、シーンの対象へと 1 段ずつ掘り下げる。
void OpenScriptRow(EditorContext& ctx, ScriptViewState& view, const ScriptProfileRow& row, int group)
{
    const auto& descriptor = row.descriptor;
    if (group == GROUP_INSTANCE) {
        if (TargetExists(ctx, descriptor, row.context)) {
            SelectEntity(ctx, descriptor.objectEntity);
        }
        return;
    }
    std::snprintf(view.type, sizeof(view.type), "%s", scene::ScriptFactory::DisplayName(descriptor.typeName).c_str());
    if (group == GROUP_CALLBACK) {
        std::snprintf(view.callback, sizeof(view.callback), "%s", scene::ScriptProfiler::GetCallbackName(descriptor.callbackKind));
    }
    view.group = group + 1;
}

void DrawScriptRowTooltip(const ScriptProfileRow& row, int group)
{
    if (!ImGui::BeginItemTooltip()) {
        return;
    }
    static constexpr const char* HINTS[] = {
        "Click to see its callbacks.",
        "Click to see each instance.",
        "Click to select the object in the scene.",
    };
    ImGui::TextUnformatted(LOCT(HINTS[group]));
    if (group == GROUP_INSTANCE) {
        ImGui::TextDisabled("%s", scene::ScriptFactory::DisplayName(row.descriptor.typeName).c_str());
    }
    if (row.faults > 0) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), LOCT("Threw %llu times (%.3f ms)"), static_cast<unsigned long long>(row.faults), row.faultElapsedMs);
    }
    ImGui::TextDisabled(LOCT("Averaged over %llu frames; %llu were left out."), static_cast<unsigned long long>(row.validFrames), static_cast<unsigned long long>(row.excludedFrames));
    ImGui::EndTooltip();
}

void DrawScriptTable(EditorContext& ctx, const ScriptProfileFilter& filter)
{
    ScriptViewState& view = ctx.profilerView->scripts;
    const int group = view.group;
    const auto range = CollectRange(ctx.profilerView->script, view.range);
    auto rows = AggregateScriptProfiles(range, static_cast<ScriptProfileGroup>(group), filter);
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
        | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    const ImVec2 size = ImGui::GetContentRegionAvail();
    if (!ImGui::BeginTable("ScriptTimes", static_cast<int>(ScriptColumn::COUNT), FLAGS, size)) {
        return;
    }
    const float font = ImGui::GetFontSize();
    const auto column = [font](const char* label, ScriptColumn value, ImGuiTableColumnFlags extra = ImGuiTableColumnFlags_None) {
        ImGui::TableSetupColumn(LOC(label), ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending | extra, font * 5.6f, static_cast<ImGuiID>(value));
    };
    ImGui::TableSetupColumn(LOC("Script name"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, 0.0f, static_cast<ImGuiID>(ScriptColumn::NAME));
    column("ms per frame", ScriptColumn::PER_FRAME, ImGuiTableColumnFlags_DefaultSort);
    column("Self ms", ScriptColumn::SELF);
    column("Peak frame", ScriptColumn::PEAK, HideWhenNarrow(size.x, 48.0f));
    column("Calls", ScriptColumn::CALLS);
    column("ms per call", ScriptColumn::PER_CALL, HideWhenNarrow(size.x, 54.0f));
    column("Of all scripts", ScriptColumn::SHARE, HideWhenNarrow(size.x, 42.0f));
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    SortScriptRows(rows, group);

    for (size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        ImGui::PushID(static_cast<int>(index));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const std::string label = RowLabel(row.descriptor, group);
        const bool faulted = row.faults > 0;
        if (faulted) {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Danger));
        }
        if (ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_SpanAllColumns)) {
            OpenScriptRow(ctx, view, row, group);
        }
        if (faulted) {
            ImGui::PopStyleColor();
        }
        DrawScriptRowTooltip(row, group);
        ImGui::TableNextColumn();
        CellMs(row.avgPerFrameMs, row.validFrames != 0);
        ImGui::TableNextColumn();
        CellMs(SelfPerFrameMs(row), row.selfAvailable && row.completedCalls != 0);
        ImGui::TableNextColumn();
        CellMs(row.peakFrameMs, row.validFrames != 0);
        ImGui::TableNextColumn();
        char calls[24];
        std::snprintf(calls, sizeof(calls), "%.4g", CallsPerFrame(row));
        TextRight(calls);
        ImGui::SetItemTooltip(LOCT("%llu calls in this range"), static_cast<unsigned long long>(row.calls));
        ImGui::TableNextColumn();
        CellMs(row.avgPerCallMs, row.completedCalls != 0);
        ImGui::TableNextColumn();
        if (row.shareAvailable) {
            BudgetBar(row.share, 1.0, EditorTheme::ColorU32(ThemeColor::Accent));
        } else {
            CellMs(0.0, false);
        }
        ImGui::PopID();
    }
    if (rows.empty()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", LOCT("No script ran in this range."));
    }
    ImGui::EndTable();
}

/// @brief 条件に合う標本と、その親を集める。親を残すのは、呼び出し元が分かるようにするため。
std::unordered_set<uint64_t> CollectCallTreeSamples(const scene::ScriptProfileSnapshot& snapshot, const ScriptProfileFilter& filter)
{
    std::unordered_map<uint64_t, uint64_t> parents;
    for (const auto& sample : snapshot.samples) {
        parents.emplace(sample.sampleId, sample.parentSampleId);
    }
    std::unordered_set<uint64_t> included;
    for (const auto& sample : snapshot.samples) {
        const auto* descriptor = FindScriptDescriptor(snapshot, sample.sampleKey);
        const auto* context = descriptor != nullptr ? FindScriptContext(snapshot, descriptor->executionContextId) : nullptr;
        if (context == nullptr || !MatchesScriptProfile(*descriptor, *context, filter)) {
            continue;
        }
        uint64_t id = sample.sampleId;
        while (id != 0 && included.insert(id).second) {
            const auto parent = parents.find(id);
            id = parent == parents.end() ? 0 : parent->second;
        }
    }
    return included;
}

void DrawScriptCallTree(EditorContext& ctx, const scene::ScriptProfileSnapshot& snapshot, const ScriptProfileFilter& filter)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("ScriptCallTree", 4, FLAGS, ImGui::GetContentRegionAvail())) {
        return;
    }
    const float font = ImGui::GetFontSize();
    ImGui::TableSetupColumn(LOC("Script call"), ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn(LOC("Scene object"), ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn(LOC("Total ms"), ImGuiTableColumnFlags_WidthFixed, font * 5.0f);
    ImGui::TableSetupColumn(LOC("Self ms"), ImGuiTableColumnFlags_WidthFixed, font * 5.0f);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    const auto included = CollectCallTreeSamples(snapshot, filter);
    for (const auto& sample : snapshot.samples) {
        const auto* descriptor = included.contains(sample.sampleId) ? FindScriptDescriptor(snapshot, sample.sampleKey) : nullptr;
        const auto* context = descriptor != nullptr ? FindScriptContext(snapshot, descriptor->executionContextId) : nullptr;
        if (context == nullptr) {
            continue;
        }
        ImGui::PushID(static_cast<int>(sample.sampleId));
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + static_cast<float>(sample.depth) * font);
        const bool complete = sample.status == profiler::ProfileSampleStatus::COMPLETE;
        const std::string label = RowLabel(*descriptor, GROUP_CALLBACK);
        if (complete) {
            ImGui::TextUnformatted(label.c_str());
        } else {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", label.c_str());
            ImGui::SetItemTooltip("%s", LOCT("It threw or was cut off before it finished."));
        }
        ImGui::TableNextColumn();
        const bool exists = TargetExists(ctx, *descriptor, *context);
        ImGui::BeginDisabled(!exists);
        if (ImGui::Selectable(descriptor->objectName.c_str())) {
            SelectEntity(ctx, descriptor->objectEntity);
        }
        ImGui::EndDisabled();
        if (!exists && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", LOCT("The object no longer exists."));
        }
        ImGui::TableNextColumn();
        CellMs(sample.inclusiveMs);
        ImGui::TableNextColumn();
        CellMs(sample.selfMs, sample.selfAvailable);
        ImGui::PopID();
    }
    ImGui::EndTable();
}

} // namespace

void DrawProfilerScriptTab(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const bool recording = scene::ScriptProfiler::IsRecording();
    const auto snapshot = st.script.selected;
    if (!snapshot && !recording) {
        const bool start = widgets::EmptyState(icons::Or(icons::kTimeline, nullptr), LOCT("Script calls are not being recorded"),
            LOCT("Turn this on to see which C# script and which callback takes the time. It adds a little cost while it is on."),
            LOC("Start recording scripts"));
        if (start) {
            OpArgs args;
            args.Set("recording", true);
            RunOperator(ctx, "profiler.script.set_recording", args);
        }
        return;
    }
    if (!snapshot) {
        widgets::EmptyState(icons::Or(icons::kTimeline, nullptr), LOCT("No script data for this frame"),
            LOCT("It was not being recorded at that time. Go back to the latest frame."));
        return;
    }

    DrawScriptToolbar(st.scripts);
    if (!snapshot->complete) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Some calls were lost in this frame; the totals are partial."));
    }
    const auto filter = BuildFilter(st.scripts);
    if (!filter) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Enter the scene generation as a number."));
        return;
    }
    if (st.scripts.callTree) {
        DrawScriptCallTree(ctx, *snapshot, *filter);
    } else {
        DrawScriptTable(ctx, *filter);
    }
}

} // namespace fbzz::editor::profilerview
