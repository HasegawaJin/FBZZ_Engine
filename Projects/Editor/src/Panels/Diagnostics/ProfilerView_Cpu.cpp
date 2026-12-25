/// @file    ProfilerView_Cpu.cpp
/// @brief   CPU タブ (分類の絞り込み・重い順の表・階層の表・選んだ処理の詳細) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <UI/PanelToolbar.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr double CHIP_MIN_MS = 0.05; ///< 分類の絞り込みに並べる、最低限の時間 [ms]。
constexpr size_t DETAIL_ROW_COUNT = 6; ///< 詳細に並べる処理の件数。
constexpr double INCREASE_MIN_MS = 0.1; ///< 増えた処理の一覧に載せる、最低限の増加 [ms]。
constexpr double INCREASE_MIN_RATIO = 1.25; ///< 増えた処理の一覧に載せる、最低限の倍率。

/// @brief CPU の表の列。並べ替えの指定にも使う。
enum class CpuColumn : int {
    NAME,   ///< 処理名。
    TOTAL,  ///< 子を含む時間。
    SELF,   ///< 子を除く時間。
    BUDGET, ///< 目標フレーム時間に対する割合。
    CALLS,  ///< 呼び出し回数。
    RATIO,  ///< 普段の何倍か。
    COUNT   ///< 列の数。並べ替えの指定が無いことも表す。
};

struct CpuSort {
    CpuColumn column = CpuColumn::COUNT; ///< 並べ替える列。
    bool descending = true; ///< true なら降順。
};

/// @brief 階層の表を描く間に使い回す値。
struct TreeDrawContext {
    const std::vector<char>* visible = nullptr; ///< ノードごとの、表示するかの印。
    CpuSort sort; ///< 並べ替えの設定。
    bool filtering = false; ///< 絞り込み中なら true。
    double budgetMs = 0.0; ///< 目標フレーム時間 [ms]。
};

/// @brief その行で «重さ» として扱う時間 [ms]。重い順の表は自身、階層の表は子を含む時間で比べる。
/// @note 履歴の系列も同じ約束で値を持つ。混ぜると «普段比» が別の数字どうしの比較になる。
template<class Row>
double WeightMs(const Row& row, bool flat)
{
    return flat ? row.selfMs : row.totalMs;
}

template<class Row>
bool WeightAvailable(const Row& row, bool flat)
{
    return flat ? row.selfAvailable : row.totalAvailable;
}

void ToggleSelection(ProfilerFilterState& filter, const std::string& key, const char* label)
{
    if (filter.selectedKey == key) {
        filter.selectedKey.clear();
        filter.selectedLabel.clear();
        return;
    }
    filter.selectedKey = key;
    filter.selectedLabel = label;
}

/// @brief 選んだ分類の中を、区分ごとの時間に分けて並べる。
/// @note 時間が 0 の区分も並べる。その場の値だけで決めると、並びが毎回変わって押しにくい。
void DrawGroupChips(ProfilerViewState& st, const ProfilerCategory& category)
{
    const auto breakdown = detail::BreakDownGroups(st.profTree, category.id);
    const float indent = ImGui::GetFontSize();
    bool first = true;
    ImGui::Indent(indent);
    for (const auto& group : detail::ProfilerGroups()) {
        if (group.category != category.id) {
            continue;
        }
        const bool active = st.filter.group == group.id;
        const ImU32 color = group.color != 0 ? group.color : category.color;
        if (FilterChip(static_cast<int>(group.id), LOCT(group.name), breakdown.Of(group.id), color, active, st.filter.group.has_value(), first)) {
            st.filter.group = active ? std::nullopt : std::optional(group.id);
        }
    }
    if (!first && breakdown.otherMs >= CHIP_MIN_MS) {
        ImGui::SameLine(0.0f, ImGui::GetFontSize() * 0.9f);
        ImGui::TextDisabled("%s %.1f", LOCT("Others"), breakdown.otherMs);
    }
    ImGui::Unindent(indent);
}

/// @brief 分類ごとの時間を並べ、押すとその分類だけに絞り込む。絞り込んだ分類は、下の段で中の区分に分ける。
void DrawCategoryChips(ProfilerViewState& st, const PerformanceCapture& frame)
{
    const auto breakdown = detail::BreakDownMainThread(st.profTree, frame.cpuFrameElapsedMs);
    const auto usual = detail::MedianBreakdown(st.profHistory.breakdowns);
    bool first = true;
    for (const auto& category : detail::ProfilerCategories()) {
        // 普段の値も見て決める。その場の値だけで決めると、並びが毎回変わって押しにくい。
        const bool active = st.filter.category == category.id;
        const double ms = breakdown.Of(category.id);
        if (!active && (std::max)(ms, usual.Of(category.id)) < CHIP_MIN_MS) {
            continue;
        }
        if (FilterChip(static_cast<int>(category.id), LOCT(category.name), ms, category.color, active, st.filter.category.has_value(), first)) {
            st.filter.SelectCategory(active ? std::nullopt : std::optional(category.id));
        }
    }
    if (st.filter.category) {
        ImGui::PushID("##groups");
        DrawGroupChips(st, detail::ProfilerCategoryInfo(*st.filter.category));
        ImGui::PopID();
    }
}

/// @brief 比べる相手 («普段» か、利用者が選んだフレーム) を示し、切り替える。
void DrawReferenceControl(ProfilerViewState& st, const PerformanceCapture& frame)
{
    if (st.reference.serial == 0) {
        const char* label = LOC("Compare with this frame");
        toolbar::SameLineIfFits(toolbar::ButtonWidth(label));
        if (ImGui::Button(label)) {
            SetReferenceFrame(st, frame);
        }
        ImGui::SetItemTooltip("%s", LOCT("Uses the current frame as the base for the \"vs usual\" column.\nMove to another frame to see what changed."));
        return;
    }
    char label[96];
    std::snprintf(label, sizeof(label), LOCT("Comparing with frame %llu"), static_cast<unsigned long long>(st.reference.serial));
    const std::string button = std::string(label) + "  x###clearReference";
    toolbar::SameLineIfFits(toolbar::ButtonWidth(button.c_str()));
    if (ImGui::Button(button.c_str())) {
        st.reference = {};
    }
    ImGui::SetItemTooltip("%s", LOCT("Click to compare with the usual time again."));
}

CpuSort ReadSort(bool& changed)
{
    CpuSort sort;
    changed = false;
    if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
        sort.column = static_cast<CpuColumn>(specs->Specs[0].ColumnUserID);
        sort.descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
        changed = specs->SpecsDirty;
        specs->SpecsDirty = false;
    }
    return sort;
}

template<class Row>
double SortValue(ProfilerViewState& st, const Row& row, CpuColumn column, bool flat)
{
    switch (column) {
    case CpuColumn::TOTAL:
        return row.totalMs;
    case CpuColumn::SELF:
        return row.selfMs;
    case CpuColumn::BUDGET:
        return WeightMs(row, flat);
    case CpuColumn::CALLS:
        return static_cast<double>(row.calls);
    case CpuColumn::RATIO: {
        const auto baseline = CpuBaselineMs(st, row.key);
        return baseline && *baseline > 0.0 ? WeightMs(row, flat) / *baseline : 0.0;
    }
    default:
        return 0.0;
    }
}

template<class Row>
bool SortBefore(ProfilerViewState& st, const Row& a, const Row& b, const CpuSort& sort, bool flat)
{
    if (sort.column == CpuColumn::COUNT) {
        return false;
    }
    if (sort.column == CpuColumn::NAME) {
        const int order = std::strcmp(a.name, b.name);
        return sort.descending ? order > 0 : order < 0;
    }
    const double left = SortValue(st, a, sort.column, flat);
    const double right = SortValue(st, b, sort.column, flat);
    return sort.descending ? left > right : left < right;
}

int SortSignature(const CpuSort& sort)
{
    return static_cast<int>(sort.column) * 2 + static_cast<int>(sort.descending);
}

bool BeginCpuTable(const char* id, const ImVec2& size, bool flat)
{
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter
        | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    if (!ImGui::BeginTable(id, static_cast<int>(CpuColumn::COUNT), FLAGS, size)) {
        return false;
    }
    const float font = ImGui::GetFontSize();
    const auto column = [](const char* label, float width, CpuColumn value, ImGuiTableColumnFlags extra) {
        const ImGuiTableColumnFlags flags = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending | extra;
        ImGui::TableSetupColumn(LOC(label), flags, width, static_cast<ImGuiID>(value));
    };
    ImGui::TableSetupColumn(LOC("Process"), ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, 0.0f, static_cast<ImGuiID>(CpuColumn::NAME));
    column("Total ms", font * 4.6f, CpuColumn::TOTAL, flat ? ImGuiTableColumnFlags_None : ImGuiTableColumnFlags_DefaultSort);
    column("Self ms", font * 4.6f, CpuColumn::SELF, flat ? ImGuiTableColumnFlags_DefaultSort : ImGuiTableColumnFlags_None);
    column("Of target", font * 6.5f, CpuColumn::BUDGET, HideWhenNarrow(size.x, 44.0f));
    column("Calls", font * 3.6f, CpuColumn::CALLS, HideWhenNarrow(size.x, 34.0f));
    column("vs usual", font * 4.6f, CpuColumn::RATIO, ImGuiTableColumnFlags_None);
    ImGui::TableSetupScrollFreeze(0, 1);

    // 見出しだけでは意味の分からない列があるので、ホバーで説明を出す。
    static constexpr const char* TOOLTIPS[] = {
        "Click a row to see its details.",
        "Time including everything called from it.",
        "Time spent in it, without what it called. Look here for the actual work.",
        "How much of the target frame time it uses.",
        "How many times it ran in this frame.",
        "Compared with its middle value over the recent frames.",
    };
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int index = 0; index < static_cast<int>(CpuColumn::COUNT); ++index) {
        if (!ImGui::TableSetColumnIndex(index)) {
            continue;
        }
        ImGui::TableHeader(ImGui::TableGetColumnName(index));
        ImGui::SetItemTooltip("%s", LOCT(TOOLTIPS[index]));
    }
    return true;
}

/// @brief 行の左端に、分類の色の印を付ける。
void DrawCategoryMark(ImU32 color)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float left = ImGui::GetWindowPos().x + 1.0f;
    ImGui::GetWindowDrawList()->AddRectFilled({left, origin.y}, {left + 3.0f, origin.y + ImGui::GetTextLineHeight()}, color, 1.0f);
}

template<class Row>
void DrawValueCells(ProfilerViewState& st, const Row& row, bool flat, double budgetMs)
{
    // 直前まで見えていて今は無い行は、位置だけ残して値を消す。行が抜けて表が上下に揺れるのを防ぐ。
    if (!row.present) {
        for (int column = 1; column < static_cast<int>(CpuColumn::COUNT); ++column) {
            ImGui::TableNextColumn();
            TextRight("-", EditorTheme::ColorU32(ThemeColor::TextFaint));
        }
        return;
    }
    ImGui::TableNextColumn();
    CellMs(row.totalMs, row.totalAvailable);
    ImGui::TableNextColumn();
    CellMs(row.selfMs, row.selfAvailable);
    ImGui::TableNextColumn();
    if (WeightAvailable(row, flat)) {
        BudgetBar(WeightMs(row, flat), budgetMs, row.category.color);
    } else {
        CellMs(0.0, false);
    }
    ImGui::TableNextColumn();
    char calls[16];
    std::snprintf(calls, sizeof(calls), "%d", row.calls);
    TextRight(calls, row.calls <= 1 ? EditorTheme::ColorU32(ThemeColor::TextFaint) : 0);
    ImGui::TableNextColumn();
    const bool comparable = WeightAvailable(row, flat) && WeightMs(row, flat) >= COMPARABLE_MS;
    CellRatio(WeightMs(row, flat), comparable ? CpuBaselineMs(st, row.key) : std::nullopt);
}

void DrawEmptyRow()
{
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextDisabled("%s", LOCT("Nothing matches the search."));
}

void DrawTreeRow(ProfilerViewState& st, int index, const TreeDrawContext& context)
{
    const AnalysisProfNode& node = st.visibleProfTree.nodes[static_cast<size_t>(index)];
    std::vector<int> children;
    for (const int child : node.children) {
        if ((*context.visible)[static_cast<size_t>(child)]) {
            children.push_back(child);
        }
    }
    std::stable_sort(children.begin(), children.end(), [&](int a, int b) {
        return st.cpuTreeRanks.at(st.visibleProfTree.nodes[static_cast<size_t>(a)].key)
            < st.cpuTreeRanks.at(st.visibleProfTree.nodes[static_cast<size_t>(b)].key);
    });

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAllColumns | ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_OpenOnDoubleClick;
    if (children.empty()) {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }
    if (st.filter.selectedKey == node.key) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    // 絞り込み中は、一致した行の親を全て開く。閉じたままだと «一致したのに見えない» になる。
    if (context.filtering) {
        ImGui::SetNextItemOpen(true);
    } else if (const auto saved = st.cpuExpanded.find(node.key); saved != st.cpuExpanded.end()) {
        ImGui::SetNextItemOpen(saved->second);
    } else if (node.depth < 1) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }

    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    DrawCategoryMark(node.category.color);
    if (!node.present) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::TextFaint));
    }
    // ワーカーの時間はメインスレッドと同時に進む。合計へ足して読まれないように印を付ける。
    const char* suffix = node.external ? LOCT("  (parallel)") : "";
    const bool open = ImGui::TreeNodeEx(node.key.c_str(), flags, "%s%s", node.name, suffix);
    if (!node.present) {
        ImGui::PopStyleColor();
    }
    if (!context.filtering && !children.empty()) {
        st.cpuExpanded[node.key] = open;
    }
    if (st.filter.revealKey == node.key) {
        ImGui::SetScrollHereY();
        st.filter.revealKey.clear();
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
        ToggleSelection(st.filter, node.key, node.name);
    }
    DrawValueCells(st, node, false, context.budgetMs);

    if (open && !children.empty()) {
        for (const int child : children) {
            DrawTreeRow(st, child, context);
        }
        ImGui::TreePop();
    }
}

void DrawTreeTable(ProfilerViewState& st, const ImVec2& size, double budgetMs)
{
    // 親は子より前に並ぶので、後ろから回せば、親を決める前に子の判定が終わる。
    const auto& nodes = st.visibleProfTree.nodes;
    const bool filtering = st.filter.IsActive();
    std::vector<char> visible(nodes.size(), 0);
    for (size_t index = nodes.size(); index-- > 0;) {
        const auto& node = nodes[index];
        const bool matches = !filtering || st.filter.Matches(node.name, node.category.id);
        const bool childVisible = std::any_of(node.children.begin(), node.children.end(), [&](int child) { return visible[static_cast<size_t>(child)] != 0; });
        visible[index] = matches || childVisible ? 1 : 0;
    }
    if (!BeginCpuTable("CpuHierarchy##Analysis", size, false)) {
        return;
    }

    bool sortChanged = false;
    const TreeDrawContext context{&visible, ReadSort(sortChanged), filtering, budgetMs};
    std::vector<int> ordered(nodes.size());
    for (size_t index = 0; index < ordered.size(); ++index) {
        ordered[index] = static_cast<int>(index);
    }
    const auto key = [&](int index) -> const std::string& { return nodes[static_cast<size_t>(index)].key; };
    const auto before = [&](int a, int b) {
        return SortBefore(st, nodes[static_cast<size_t>(a)], nodes[static_cast<size_t>(b)], context.sort, false);
    };
    st.cpuTreeOrder.Apply(ordered, key, before, SortSignature(context.sort), ImGui::GetTime() * 1000.0, sortChanged);
    st.cpuTreeRanks.clear();
    for (size_t rank = 0; rank < ordered.size(); ++rank) {
        st.cpuTreeRanks.emplace(nodes[static_cast<size_t>(ordered[rank])].key, rank);
    }

    // 開閉は cpuExpanded が正本。ImGui の窓に残すと、消えた区間の ID が溜まり続けるため、使い捨ての置き場を渡す。
    ImGuiStorage* previousStorage = ImGui::GetStateStorage();
    st.cpuTreeStorage.Clear();
    ImGui::SetStateStorage(&st.cpuTreeStorage);
    ImGui::PushID(static_cast<int>(st.cpuRows.Generation()));
    bool drawn = false;
    std::vector<int> roots = st.visibleProfTree.roots;
    std::stable_sort(roots.begin(), roots.end(), [&](int a, int b) { return st.cpuTreeRanks.at(key(a)) < st.cpuTreeRanks.at(key(b)); });
    for (const int root : roots) {
        if (visible[static_cast<size_t>(root)]) {
            DrawTreeRow(st, root, context);
            drawn = true;
        }
    }
    ImGui::PopID();
    ImGui::SetStateStorage(previousStorage);
    if (!drawn) {
        DrawEmptyRow();
    }
    ImGui::EndTable();
}

void DrawRankedTable(ProfilerViewState& st, const ImVec2& size, double budgetMs)
{
    const auto& flat = st.visibleProfTree.flat;
    std::vector<int> rows;
    rows.reserve(flat.size());
    for (size_t index = 0; index < flat.size(); ++index) {
        if (st.filter.Matches(flat[index].name, flat[index].category.id)) {
            rows.push_back(static_cast<int>(index));
        }
    }
    if (!BeginCpuTable("CpuRanked##Analysis", size, true)) {
        return;
    }

    bool sortChanged = false;
    const CpuSort sort = ReadSort(sortChanged);
    const auto key = [&](int index) -> const std::string& { return flat[static_cast<size_t>(index)].key; };
    const auto before = [&](int a, int b) { return SortBefore(st, flat[static_cast<size_t>(a)], flat[static_cast<size_t>(b)], sort, true); };
    st.cpuFlatOrder.Apply(rows, key, before, SortSignature(sort), ImGui::GetTime() * 1000.0, sortChanged);

    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(rows.size()));
    while (clipper.Step()) {
        for (int position = clipper.DisplayStart; position < clipper.DisplayEnd; ++position) {
            const AnalysisProfFlatRow& row = flat[static_cast<size_t>(rows[static_cast<size_t>(position)])];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            DrawCategoryMark(row.category.color);
            ImGui::PushID(row.key.c_str());
            if (ImGui::Selectable(row.name, st.filter.selectedKey == row.key, ImGuiSelectableFlags_SpanAllColumns)) {
                ToggleSelection(st.filter, row.key, row.name);
            }
            ImGui::PopID();
            if (row.external) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", LOCT("  (parallel)"));
            }
            DrawValueCells(st, row, true, budgetMs);
        }
    }
    if (rows.empty()) {
        DrawEmptyRow();
    }
    ImGui::EndTable();
}

/// @brief 履歴の折れ線と、普段・最大の時間を出す。
void DrawHistoryBlock(ProfilerViewState& st, const std::string& key)
{
    const auto values = detail::AnalysisProfSeriesValues(st.profHistory, key);
    Sparkline("##cpuHistory", values, ImGui::GetFontSize() * 3.6f);
    double peak = 0.0;
    for (const float value : values) {
        if (std::isfinite(value)) {
            peak = (std::max)(peak, static_cast<double>(value));
        }
    }
    char text[64];
    if (const auto usual = CpuBaselineMs(st, key)) {
        std::snprintf(text, sizeof(text), "%.3f ms", *usual);
        KeyValueRow(st.reference.serial != 0 ? LOCT("Base frame") : LOCT("Usual"), text);
    }
    std::snprintf(text, sizeof(text), "%.3f ms", peak);
    KeyValueRow(LOCT("Highest"), text);
}

/// @brief 詳細の一覧の 1 行を出す。押すとその処理を選ぶ。
/// @return 押されたら true。
bool DrawDetailLink(ProfilerFilterState& filter, const std::string& key, const char* name, const char* value, ImU32 valueColor = 0)
{
    const float width = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value).x - ImGui::GetStyle().ItemSpacing.x;
    const std::string label = widgets::ElideToWidth(name, width);
    ImGui::PushID(key.c_str());
    const bool pressed = ImGui::Selectable(label.c_str(), false, ImGuiSelectableFlags_None, {width, 0.0f});
    if (pressed) {
        filter.selectedKey = key;
        filter.selectedLabel = name;
    }
    ImGui::PopID();
    ImGui::SameLine();
    TextRight(value, valueColor);
    return pressed;
}

/// @brief まとめた一覧の行に対応する階層の行を選び、親を開いて見える位置まで送る。
/// @note 同じ名前が何か所かにあるときは、最も時間を使っている所を選ぶ。
void RevealInTree(ProfilerViewState& st, const AnalysisProfFlatRow& row)
{
    const AnalysisProfNode* heaviest = nullptr;
    for (const auto& node : st.visibleProfTree.nodes) {
        const bool same = node.category.id == row.category.id && std::strcmp(node.name, row.name) == 0;
        if (same && (heaviest == nullptr || node.selfMs > heaviest->selfMs)) {
            heaviest = &node;
        }
    }
    if (heaviest == nullptr) {
        return;
    }
    st.filter.selectedKey = heaviest->key;
    st.filter.revealKey = heaviest->key;

    // 親をたどって開く。閉じたままだと、選んでも表には何も現れない。
    std::string key = heaviest->key;
    const auto& entries = st.cpuRows.Rows();
    while (!key.empty()) {
        const auto entry = std::find_if(entries.begin(), entries.end(), [&](const auto& candidate) { return candidate.value.key == key; });
        if (entry == entries.end()) {
            break;
        }
        key = entry->value.parentKey;
        if (!key.empty()) {
            st.cpuExpanded[key] = true;
        }
    }
}

/// @brief 普段より時間が増えた処理を、増えた量の多い順に並べる。何も選んでいないときの手がかりにする。
void DrawIncreasedProcesses(ProfilerViewState& st)
{
    struct Increase {
        const AnalysisProfFlatRow* row = nullptr; ///< 増えた処理。
        double ms = 0.0; ///< 増えた時間 [ms]。
    };
    std::vector<Increase> increases;
    for (const auto& row : st.visibleProfTree.flat) {
        // 待ちは他の処理が遅れた結果なので、原因の候補には並べない。
        const bool candidate = row.present && row.selfAvailable && row.selfMs >= INCREASE_MIN_MS && row.category.id != ProfilerCategoryId::WAITING;
        const auto baseline = candidate ? CpuBaselineMs(st, row.key) : std::nullopt;
        if (baseline && row.selfMs - *baseline >= INCREASE_MIN_MS && row.selfMs >= *baseline * INCREASE_MIN_RATIO) {
            increases.push_back({&row, row.selfMs - *baseline});
        }
    }
    std::stable_sort(increases.begin(), increases.end(), [](const Increase& a, const Increase& b) { return a.ms > b.ms; });

    ImGui::TextUnformatted(LOCT("Took longer than usual"));
    ImGui::Separator();
    if (increases.empty()) {
        ImGui::TextDisabled("%s", LOCT("Every process is about the same as usual."));
    }
    const size_t count = (std::min)(increases.size(), DETAIL_ROW_COUNT);
    for (size_t index = 0; index < count; ++index) {
        char value[32];
        std::snprintf(value, sizeof(value), "+%.2f ms", increases[index].ms);
        const auto& row = *increases[index].row;
        if (DrawDetailLink(st.filter, row.key, row.name, value, EditorTheme::ColorU32(ThemeColor::Warning)) && st.filter.mode != CpuViewMode::RANKED) {
            RevealInTree(st, row);
        }
    }
    ImGui::Spacing();
}

/// @brief 選んだ処理の直下で、時間を使っている処理を並べる。
void DrawHeaviestChildren(ProfilerViewState& st, const AnalysisProfNode& node)
{
    std::vector<int> children = node.children;
    const auto& nodes = st.visibleProfTree.nodes;
    std::erase_if(children, [&](int child) { return !nodes[static_cast<size_t>(child)].present; });
    if (children.empty()) {
        return;
    }
    std::stable_sort(children.begin(), children.end(), [&](int a, int b) {
        return nodes[static_cast<size_t>(a)].totalMs > nodes[static_cast<size_t>(b)].totalMs;
    });
    ImGui::Spacing();
    ImGui::TextDisabled("%s", LOCT("What it called"));
    const size_t count = (std::min)(children.size(), DETAIL_ROW_COUNT);
    for (size_t position = 0; position < count; ++position) {
        const auto& child = nodes[static_cast<size_t>(children[position])];
        char value[32];
        std::snprintf(value, sizeof(value), "%.2f ms", child.totalMs);
        DrawDetailLink(st.filter, child.key, child.name, value);
    }
}

/// @brief 物理の処理を選んだときに、当たり判定の表示を切り替えるボタンを出す。
void DrawRelatedActions(EditorContext& ctx, const ProfilerCategory& category)
{
    if (category.id != ProfilerCategoryId::PHYSICS) {
        return;
    }
    ImGui::Spacing();
    if (ImGui::Button(LOC("Show colliders in the scene"))) {
        RunOperator(ctx, "render.show_colliders");
    }
}

template<class Row>
void DrawRowDetails(EditorContext& ctx, const Row& row, bool flat)
{
    ProfilerViewState& st = *ctx.profilerView;
    widgets::WrappedText(row.name);
    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(row.category.color), "%s", LOCT(row.category.name));
    if (const auto group = detail::ClassifyProfilerGroup(row.name, row.category.id)) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", LOCT(detail::ProfilerGroups()[static_cast<size_t>(*group)].name));
    }
    ImGui::Separator();
    if (!row.present) {
        ImGui::TextDisabled("%s", LOCT("Did not run in this frame."));
    } else {
        char text[64];
        if (row.totalAvailable) {
            std::snprintf(text, sizeof(text), "%.3f ms", row.totalMs);
            KeyValueRow(LOCT("Total time"), text);
        }
        if (row.selfAvailable) {
            std::snprintf(text, sizeof(text), "%.3f ms", row.selfMs);
            KeyValueRow(LOCT("Self time"), text);
        }
        if (row.calls > 1 && WeightAvailable(row, flat)) {
            std::snprintf(text, sizeof(text), LOCT("%d calls, %.4f ms each"), row.calls, WeightMs(row, flat) / row.calls);
            KeyValueRow(LOCT("Per call"), text);
        }
    }
    ImGui::Spacing();
    DrawHistoryBlock(st, row.key);
}

void DrawCpuDetails(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto& tree = st.visibleProfTree;
    const auto selected = [&](const auto& row) { return row.key == st.filter.selectedKey; };
    if (const auto node = std::find_if(tree.nodes.begin(), tree.nodes.end(), selected); node != tree.nodes.end()) {
        DrawRowDetails(ctx, *node, false);
        DrawRelatedActions(ctx, node->category);
        DrawHeaviestChildren(st, *node);
        return;
    }
    if (const auto row = std::find_if(tree.flat.begin(), tree.flat.end(), selected); row != tree.flat.end()) {
        DrawRowDetails(ctx, *row, true);
        DrawRelatedActions(ctx, row->category);
        return;
    }
    if (!st.filter.selectedKey.empty()) {
        widgets::TextWrapped("%s", st.filter.selectedLabel.c_str());
        ImGui::TextDisabled("%s", LOCT("Did not run in this frame."));
        return;
    }
    DrawIncreasedProcesses(st);
    widgets::NoteText(LOCT("Select a row to see its history and what it called."));
}

} // namespace

void DrawProfilerCpuTab(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto frame = st.performance.selected;
    if (!frame) {
        return;
    }

    static constexpr const char* MODES[] = {"Heaviest first", "Hierarchy view", "Timeline view"};
    int mode = static_cast<int>(st.filter.mode);
    if (SegmentedControl(MODES, static_cast<int>(std::size(MODES)), mode)) {
        st.filter.mode = static_cast<CpuViewMode>(mode);
        st.filter.selectedKey.clear();
        st.filter.selectedLabel.clear();
    }
    ImGui::SameLine();
    toolbar::SearchField("##cpuSearch", "Search processes...", st.filter.nameFilter, sizeof(st.filter.nameFilter), ImGui::GetFontSize() * 15.0f);
    DrawReferenceControl(st, *frame);
    DrawCategoryChips(st, *frame);
    ImGui::Spacing();

    const double budgetMs = FrameBudgetMs(ctx);
    const auto drawTable = [&](const ImVec2& size) {
        switch (st.filter.mode) {
        case CpuViewMode::RANKED:
            DrawRankedTable(st, size, budgetMs);
            break;
        case CpuViewMode::HIERARCHY:
            DrawTreeTable(st, size, budgetMs);
            break;
        case CpuViewMode::TIMELINE:
            DrawProfilerTimeline(st, *frame, size, budgetMs);
            break;
        }
    };
    MasterDetail(drawTable, [&] { DrawCpuDetails(ctx); });
}

} // namespace fbzz::editor::profilerview
