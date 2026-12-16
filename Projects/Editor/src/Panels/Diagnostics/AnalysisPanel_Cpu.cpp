/// @file    AnalysisPanel_Cpu.cpp
/// @brief   Profiler の CPU タブ (カテゴリ帯・階層表・フラット表・履歴グラフ) の描画。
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

enum class AnalysisProfCol : int { Name = 0, Category = 1, Total = 2, Self = 3, Share = 4, Calls = 5, Avg = 6, Peak = 7, State = 8, Count = 9 };

struct AnalysisProfSort {
    AnalysisProfCol column     = AnalysisProfCol::Count;  ///< Count = 並べ替えなし (初回観測順)
    bool            descending = true; ///< true なら降順で並べる。
};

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

} // namespace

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

} // namespace fbzz::editor
