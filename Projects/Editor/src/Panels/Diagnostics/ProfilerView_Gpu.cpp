/// @file    ProfilerView_Gpu.cpp
/// @brief   GPU タブ (描画パスごとの GPU 時間と、選んだパスの詳細) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <UI/PanelToolbar.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Scene/Systems/UI/UIInteraction.hpp>

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

/// @brief GPU の表の列。並べ替えの指定にも使う。
enum class GpuColumn : int {
    NAME,   ///< パス名。
    TIME,   ///< GPU 時間。
    BUDGET, ///< 目標フレーム時間に対する割合。
    RATIO,  ///< 普段の何倍か。
    VIEW,   ///< 描いたビュー。
    COUNT   ///< 列の数。
};

using GpuEntry = detail::ProfilerDisplayRows<detail::GpuDisplayRow>::Entry;

/// @brief 選んだフレームの GPU 時間の合計と、測れていない理由を 1 行で出す。
void DrawGpuSummary(const detail::FrameGpu& source, uint64_t serial)
{
    if (!source.snapshot) {
        ImGui::TextDisabled("%s", LOCT("Waiting for the GPU result."));
        return;
    }
    const auto& gpu = *source.snapshot;
    if (!gpu.supported) {
        ImGui::TextDisabled("%s", LOCT("This GPU cannot measure time."));
        return;
    }

    const auto summary = detail::SummarizeGpuDisplay(gpu, serial);
    char text[192];
    if (summary.totalAvailable) {
        std::snprintf(text, sizeof(text), LOCT("Whole frame %.2f ms   Render passes %.2f ms   Others %.2f ms"), summary.totalMs, summary.passSumMs,
            (std::max)(0.0, summary.totalMs - summary.passSumMs));
    } else {
        std::snprintf(text, sizeof(text), LOCT("Render passes %.2f ms (the whole frame was not measured)"), summary.passSumMs);
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SetItemTooltip("%s", LOCT("\"Others\" is the time outside the render passes, such as the editor UI and copies.\n"
                                     "Work on other GPU queues is not included."));
    if (summary.partial || gpu.droppedPassCount != 0) {
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Some passes were not measured."));
    }
    if (source.age > 0) {
        ImGui::SameLine();
        ImGui::TextDisabled(LOCT("(measured %llu frames earlier)"), static_cast<unsigned long long>(source.age));
    }
}

/// @brief パスの一覧を、見出しの指定で並べ替える。
void SortGpuRows(ProfilerViewState& st, std::vector<const GpuEntry*>& rows)
{
    ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs();
    if (specs == nullptr || specs->SpecsCount == 0) {
        return;
    }
    const auto column = static_cast<GpuColumn>(specs->Specs[0].ColumnUserID);
    const bool descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
    const auto value = [&](const GpuEntry& entry) {
        const auto& row = entry.value;
        if (column == GpuColumn::VIEW) {
            return static_cast<double>(row.source.metadata.viewId);
        }
        if (!row.available) {
            return -1.0;
        }
        if (column != GpuColumn::RATIO) {
            return row.gpuMs;
        }
        const auto baseline = GpuBaselineMs(st, row.seriesKey);
        return baseline && *baseline > 0.0 ? row.gpuMs / *baseline : 0.0;
    };
    const auto before = [&](const GpuEntry* a, const GpuEntry* b) {
        if (column == GpuColumn::NAME) {
            const int order = a->value.source.name.compare(b->value.source.name);
            return descending ? order > 0 : order < 0;
        }
        return descending ? value(*a) > value(*b) : value(*a) < value(*b);
    };
    const auto key = [](const GpuEntry* entry) -> const std::string& { return entry->value.key; };
    const int signature = static_cast<int>(column) * 2 + static_cast<int>(descending);
    st.gpuOrder.Apply(rows, key, before, signature, ImGui::GetTime() * 1000.0, specs->SpecsDirty);
    specs->SpecsDirty = false;
}

/// @brief 描画パスの区分の色。区分の無いパスは共通の色にする。
ImU32 PassColor(const std::string& pass)
{
    const auto group = detail::ClassifyRenderPass(pass);
    return group ? detail::ProfilerGroups()[static_cast<size_t>(*group)].color : EditorTheme::ColorU32(ThemeColor::Secondary);
}

/// @brief GPU 時間を、影・不透明・照明といった区分ごとに合計して並べる。押すとその区分だけに絞り込む。
void DrawPassGroupChips(ProfilerViewState& st)
{
    std::array<double, detail::PROFILER_GROUP_COUNT> groupMs{};
    std::array<bool, detail::PROFILER_GROUP_COUNT> used{};
    for (const auto& entry : st.gpuRows.Rows()) {
        const auto group = detail::ClassifyRenderPass(entry.value.source.name);
        if (!group) {
            continue;
        }
        used[static_cast<size_t>(*group)] = true;
        if (entry.present && entry.value.available) {
            groupMs[static_cast<size_t>(*group)] += entry.value.gpuMs;
        }
    }

    bool first = true;
    for (const auto& group : detail::ProfilerGroups()) {
        const bool active = st.passGroup == group.id;
        const auto index = static_cast<size_t>(group.id);
        if (!used[index] && !active) {
            continue;
        }
        if (FilterChip(static_cast<int>(index), LOCT(group.name), groupMs[index], group.color, active, st.passGroup.has_value(), first)) {
            st.passGroup = active ? std::nullopt : std::optional(group.id);
        }
    }
}

void DrawGpuRow(ProfilerViewState& st, const GpuEntry& entry, double budgetMs)
{
    const auto& row = entry.value;
    const bool current = entry.present && row.available;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    std::string label = row.source.name;
    if (row.intervalCount > 1) {
        label += "  x" + std::to_string(row.intervalCount);
    }
    ImGui::PushID(row.key.c_str());
    if (!entry.present) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
    }
    const bool selected = st.renderHistory.selectedPass == row.seriesKey;
    if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns)) {
        st.renderHistory.selectedPass = selected ? std::string{} : row.seriesKey;
        st.renderHistory.selectedPassLabel = selected ? std::string{} : row.source.name;
    }
    if (!entry.present) {
        ImGui::PopStyleColor();
    }
    ImGui::PopID();

    ImGui::TableNextColumn();
    CellMs(row.gpuMs, current);
    ImGui::TableNextColumn();
    if (current) {
        BudgetBar(row.gpuMs, budgetMs, PassColor(row.source.name));
    } else {
        CellMs(0.0, false);
    }
    ImGui::TableNextColumn();
    CellRatio(row.gpuMs, current && row.gpuMs >= COMPARABLE_MS ? GpuBaselineMs(st, row.seriesKey) : std::nullopt);
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", LOCT(RenderViewName(row.source.metadata.viewId)));
}

void DrawGpuTable(ProfilerViewState& st, const ImVec2& size, double budgetMs)
{
    std::vector<const GpuEntry*> rows;
    for (const auto& entry : st.gpuRows.Rows()) {
        const std::string& name = entry.value.source.name;
        const bool nameMatches = st.passFilter[0] == '\0' || util::StringUtils::ContainsCI(name, st.passFilter);
        if (nameMatches && (!st.passGroup || detail::ClassifyRenderPass(name) == st.passGroup)) {
            rows.push_back(&entry);
        }
    }
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
        | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable("GpuPassTimes##Analysis", static_cast<int>(GpuColumn::COUNT), FLAGS, size)) {
        return;
    }
    const float font = ImGui::GetFontSize();
    const ImGuiTableColumnFlags number = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
    ImGui::TableSetupColumn(LOC("Render pass"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, 0.0f, static_cast<ImGuiID>(GpuColumn::NAME));
    ImGui::TableSetupColumn(LOC("GPU ms"), number | ImGuiTableColumnFlags_DefaultSort, font * 4.6f, static_cast<ImGuiID>(GpuColumn::TIME));
    ImGui::TableSetupColumn(LOC("Of target"), number | HideWhenNarrow(size.x, 34.0f), font * 6.5f, static_cast<ImGuiID>(GpuColumn::BUDGET));
    ImGui::TableSetupColumn(LOC("vs usual"), number, font * 4.6f, static_cast<ImGuiID>(GpuColumn::RATIO));
    ImGui::TableSetupColumn(LOC("Drawn for"), ImGuiTableColumnFlags_WidthFixed | HideWhenNarrow(size.x, 40.0f), font * 6.5f, static_cast<ImGuiID>(GpuColumn::VIEW));
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    SortGpuRows(st, rows);
    for (const GpuEntry* entry : rows) {
        DrawGpuRow(st, *entry, budgetMs);
    }
    if (rows.empty()) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextDisabled("%s", st.passFilter[0] != '\0' || st.passGroup ? LOCT("Nothing matches the search.") : LOCT("Waiting for the GPU result."));
    }
    ImGui::EndTable();
}

/// @brief Render Pass Viewer を開き、選んだパスの出力画像を出す。
void OpenInRenderPassViewer(EditorContext& ctx, const renderer::GpuPassProfile& pass)
{
    auto settings = OpData::MakeObject();
    settings.Set("enabled", true);
    settings.Set("pass", pass.name);
    settings.Set("view", std::string(IsGameRenderView(pass.metadata.viewId) ? "game" : "scene"));
    OpArgs configure;
    configure.Set("settings", std::move(settings));
    RunOperator(ctx, "renderpass.configure", configure);
    OpArgs focus;
    focus.Set("panel", std::string("Render Pass Viewer"));
    RunOperator(ctx, "panel.focus", focus);
}

void DrawGpuDetails(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const std::string& selected = st.renderHistory.selectedPass;
    if (selected.empty()) {
        widgets::NoteText(LOCT("Select a pass to see its history and its image."));
        return;
    }
    widgets::WrappedText(st.renderHistory.selectedPassLabel.c_str());
    ImGui::Separator();

    const auto& rows = st.gpuRows.Rows();
    const auto entry = std::find_if(rows.begin(), rows.end(), [&](const auto& row) { return row.value.seriesKey == selected; });
    char text[96];
    if (entry != rows.end() && entry->present) {
        const auto& row = entry->value;
        if (row.available) {
            std::snprintf(text, sizeof(text), "%.3f ms", row.gpuMs);
            KeyValueRow("GPU", text);
        }
        std::snprintf(text, sizeof(text), "%u x %u", row.source.metadata.width, row.source.metadata.height);
        KeyValueRow(LOCT("Resolution"), text);
        KeyValueRow(LOCT("Drawn for"), LOCT(RenderViewName(row.source.metadata.viewId)));
    } else {
        ImGui::TextDisabled("%s", LOCT("Did not run in this frame."));
    }

    ImGui::Spacing();
    if (const auto history = st.renderHistory.passGpuMs.find(selected); history != st.renderHistory.passGpuMs.end()) {
        std::vector<float> values;
        float highest = 0.0f;
        for (const auto& sample : detail::BuildGpuObservationPlot(history->second, st.renderHistory.observedFrames)) {
            values.push_back(sample.ms);
            highest = (std::max)(highest, sample.ms);
        }
        Sparkline("##gpuHistory", values, ImGui::GetFontSize() * 3.6f);
        if (const auto usual = GpuBaselineMs(st, selected)) {
            std::snprintf(text, sizeof(text), "%.3f ms", *usual);
            KeyValueRow(LOCT("Usual"), text);
        }
        std::snprintf(text, sizeof(text), "%.3f ms", static_cast<double>(highest));
        KeyValueRow(LOCT("Highest"), text);
    }

    ImGui::Spacing();
    if (entry != rows.end() && ImGui::Button(LOC("Show its image"))) {
        OpenInRenderPassViewer(ctx, entry->value.source);
    }
    ImGui::SetItemTooltip("%s", LOCT("Opens the Render Pass Viewer on this pass."));
}

} // namespace

/// @note RenderSystem の viewId は UI 描画先の番号に 1 を足した値。0 は UI の描画先を持たないビュー。
const char* RenderViewName(std::uint64_t viewId)
{
    switch (viewId) {
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::GameViewport) + 1:
        return "Game View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::SceneViewport) + 1:
        return "Scene View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::CanvasEditor) + 1:
        return "Canvas Editor";
    default:
        return "Other view";
    }
}

bool IsGameRenderView(std::uint64_t viewId)
{
    return viewId == static_cast<std::uint64_t>(scene::UIRenderTargetView::GameViewport) + 1;
}

void DrawProfilerGpuTab(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto frame = st.performance.selected;
    if (!frame) {
        return;
    }
    toolbar::SearchField("##gpuSearch", "Search passes...", st.passFilter, sizeof(st.passFilter), ImGui::GetFontSize() * 15.0f);
    ImGui::SameLine();
    DrawGpuSummary(detail::ResolveFrameGpu(st.performance), frame->applicationFrameSerial);
    DrawPassGroupChips(st);
    ImGui::Spacing();

    const double budgetMs = FrameBudgetMs(ctx);
    MasterDetail([&](const ImVec2& size) { DrawGpuTable(st, size, budgetMs); }, [&] { DrawGpuDetails(ctx); });
}

} // namespace fbzz::editor::profilerview
