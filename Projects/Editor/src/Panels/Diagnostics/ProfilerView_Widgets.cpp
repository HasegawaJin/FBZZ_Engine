/// @file    ProfilerView_Widgets.cpp
/// @brief   Profiler の各タブが共有する、表のセル・折れ線・切り替えなどの描画部品。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <Editor/UI/Localization.hpp>

#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr double VISIBLE_MS = 0.005; ///< 表に 0.00 と出る時間 [ms]。これ未満は薄く出す。
constexpr double NOTABLE_INCREASE_MS = 0.2; ///< 色を付けて知らせる増加 [ms]。
constexpr double WARNING_RATIO = 1.25; ///< 普段のこの倍率から «増えた» とみなす。
constexpr double DANGER_RATIO = 2.0; ///< 普段のこの倍率から «大きく増えた» とみなす。

/// @brief 折れ線の縦の範囲を決める。
float SparklineTop(const std::vector<float>& values)
{
    float top = 0.0f;
    for (const float value : values) {
        if (std::isfinite(value)) {
            top = (std::max)(top, value);
        }
    }
    return top > 0.0f ? top * 1.15f : 1.0f;
}

/// @brief ホバー中のメモリの標本を、縦線とツールチップで示す。
void DrawMemorySampleTooltip(const char* seriesLabel, const std::vector<float>& values)
{
    const double sample = std::clamp(ImPlot::GetPlotMousePos().x, 0.0, static_cast<double>(values.size() - 1u));
    const std::size_t index = static_cast<std::size_t>(sample + 0.5);
    const double sampleX = static_cast<double>(index);

    ImPlotSpec hoverSpec;
    hoverSpec.LineColor = ImGui::GetStyleColorVec4(ImGuiCol_PlotLinesHovered);
    hoverSpec.Flags = ImPlotItemFlags_NoLegend | ImPlotItemFlags_NoFit;
    ImPlot::PlotInfLines("##hoverSample", &sampleX, 1, hoverSpec);
    ImGui::SetTooltip(LOCT("%s\n%.3f MB"), seriesLabel, static_cast<double>(values[index]));
}

} // namespace

/// @note 比例フォントでも小数点の位置を縦に揃え、桁の大小を比べられるように右へ寄せる。
void TextRight(const char* text, ImU32 color)
{
    const float width = ImGui::CalcTextSize(text).x;
    const float available = ImGui::GetContentRegionAvail().x;
    if (available > width) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + available - width);
    }
    if (color != 0) {
        ImGui::PushStyleColor(ImGuiCol_Text, color);
    }
    ImGui::TextUnformatted(text);
    if (color != 0) {
        ImGui::PopStyleColor();
    }
}

void CellMs(double ms, bool available)
{
    if (!available) {
        TextRight("-", EditorTheme::ColorU32(ThemeColor::TextFaint));
        ImGui::SetItemTooltip("%s", LOCT("Not measured in this frame."));
        return;
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.2f", ms);
    // 0.00 の並ぶ行は «ほぼ 0» なので薄くし、効いている行だけが目に入るようにする。
    TextRight(text, ms < VISIBLE_MS ? EditorTheme::ColorU32(ThemeColor::TextFaint) : 0);
}

/// @note 棒の起点はセルの左端に固定する。階層の字下げに合わせると、行どうしで長さを比べられない。
void BudgetBar(double ms, double budgetMs, ImU32 color)
{
    const double ratio = budgetMs > 0.0 ? (std::max)(ms / budgetMs, 0.0) : 0.0;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = ImGui::GetTextLineHeight();
    const float filled = width * static_cast<float>((std::min)(ratio, 1.0));
    const ImU32 fill = (color & ~IM_COL32_A_MASK) | (150u << IM_COL32_A_SHIFT);

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(origin, {origin.x + width, origin.y + height}, EditorTheme::ColorU32(ThemeColor::Field, 0.8f), 2.0f);
    drawList->AddRectFilled(origin, {origin.x + filled, origin.y + height}, fill, 2.0f);

    char text[16];
    std::snprintf(text, sizeof(text), ratio < 0.0995 ? "%.1f%%" : "%.0f%%", ratio * 100.0);
    TextRight(text, ratio < 0.0005 ? EditorTheme::ColorU32(ThemeColor::TextFaint) : 0);
}

void CellRatio(double currentMs, std::optional<double> baselineMs)
{
    const ImU32 faint = EditorTheme::ColorU32(ThemeColor::TextFaint);
    if (!baselineMs || currentMs < COMPARABLE_MS) {
        TextRight("-", faint);
        return;
    }
    if (*baselineMs < VISIBLE_MS) {
        TextRight(LOCT("Newly run"), EditorTheme::ColorU32(ThemeColor::Warning));
        ImGui::SetItemTooltip("%s", LOCT("Usually takes almost no time."));
        return;
    }

    const double ratio = currentMs / *baselineMs;
    const bool notable = currentMs - *baselineMs >= NOTABLE_INCREASE_MS;
    ImU32 color = EditorTheme::ColorU32(ThemeColor::TextMuted);
    if (notable && ratio >= DANGER_RATIO) {
        color = EditorTheme::ColorU32(ThemeColor::Danger);
    } else if (notable && ratio >= WARNING_RATIO) {
        color = EditorTheme::ColorU32(ThemeColor::Warning);
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.1fx", ratio);
    TextRight(text, color);
    ImGui::SetItemTooltip(LOCT("%.3f -> %.3f ms"), *baselineMs, currentMs);
}

void KeyValueRow(const char* label, const char* value, ImU32 valueColor)
{
    ImGui::TextDisabled("%s", label);
    // 値が長くて収まらないときは、重ねずに次の行へ送る。
    const float needed = ImGui::CalcTextSize(value).x + ImGui::GetStyle().ItemSpacing.x;
    ImGui::SameLine();
    if (ImGui::GetContentRegionAvail().x < needed) {
        ImGui::NewLine();
    }
    TextRight(value, valueColor);
}

void Sparkline(const char* id, const std::vector<float>& values, float height)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 1.0f);
    ImGui::InvisibleButton(id, {width, height});
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(origin, {origin.x + width, origin.y + height}, EditorTheme::ColorU32(ThemeColor::Field), 3.0f);
    if (values.size() < 2) {
        return;
    }

    // 未計測 (NaN) の所では線を切る。つないだり 0 に落としたりすると、測った値に見えてしまう。
    const float top = SparklineTop(values);
    const float step = width / static_cast<float>(values.size() - 1);
    const auto point = [&](size_t index) {
        return ImVec2{origin.x + step * static_cast<float>(index), origin.y + height * (1.0f - values[index] / top)};
    };
    const ImU32 line = EditorTheme::ColorU32(ThemeColor::Accent);
    const ImU32 area = EditorTheme::ColorU32(ThemeColor::Accent, 0.15f);
    for (size_t index = 1; index < values.size(); ++index) {
        if (!std::isfinite(values[index - 1]) || !std::isfinite(values[index])) {
            continue;
        }
        const ImVec2 from = point(index - 1);
        const ImVec2 to = point(index);
        drawList->AddQuadFilled({from.x, origin.y + height}, from, to, {to.x, origin.y + height}, area);
        drawList->AddLine(from, to, line, 1.5f);
    }

    if (!ImGui::IsItemHovered()) {
        return;
    }
    const float position = std::clamp((ImGui::GetIO().MousePos.x - origin.x) / step, 0.0f, static_cast<float>(values.size() - 1));
    const size_t hovered = static_cast<size_t>(position + 0.5f);
    const float x = origin.x + step * static_cast<float>(hovered);
    drawList->AddLine({x, origin.y}, {x, origin.y + height}, EditorTheme::ColorU32(ThemeColor::TextMuted, 0.6f));
    if (std::isfinite(values[hovered])) {
        ImGui::SetTooltip(LOCT("%.3f ms"), static_cast<double>(values[hovered]));
    } else {
        ImGui::SetTooltip("%s", LOCT("Not measured in this frame."));
    }
}

bool SegmentedControl(const char* const* labels, int count, int& current)
{
    bool changed = false;
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(1.0f, ImGui::GetStyle().ItemSpacing.y));
    for (int index = 0; index < count; ++index) {
        if (index > 0) {
            ImGui::SameLine();
        }
        const bool selected = current == index;
        if (selected) {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::AccentActive));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Accent));
        }
        if (ImGui::Button(LOC(labels[index])) && !selected) {
            current = index;
            changed = true;
        }
        if (selected) {
            ImGui::PopStyleColor(2);
        }
    }
    ImGui::PopStyleVar();
    return changed;
}

bool FilterChip(int id, const char* name, double ms, ImU32 color, bool active, bool filtering, bool& first)
{
    char label[96];
    std::snprintf(label, sizeof(label), "%s %.1f", name, ms);
    const float height = ImGui::GetTextLineHeight();
    const float square = height * 0.6f;
    const float width = square + 5.0f + ImGui::CalcTextSize(label).x;
    if (!first) {
        ImGui::SameLine(0.0f, ImGui::GetFontSize() * 0.9f);
        if (ImGui::GetContentRegionAvail().x < width) {
            ImGui::NewLine();
        }
    }
    first = false;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::PushID(id);
    const bool pressed = ImGui::InvisibleButton("##chip", {width, height});
    ImGui::PopID();
    const bool hovered = ImGui::IsItemHovered();
    ImGui::SetItemTooltip("%s", active ? LOCT("Click to show everything again.") : LOCT("Click to show only this."));

    const bool dimmed = filtering && !active;
    const ImU32 text = EditorTheme::ColorU32(active || hovered ? ThemeColor::Text : ThemeColor::TextMuted, dimmed ? 0.6f : 1.0f);
    const float squareTop = origin.y + (height - square) * 0.5f;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled({origin.x, squareTop}, {origin.x + square, squareTop + square}, color, 2.0f);
    drawList->AddText({origin.x + square + 5.0f, origin.y}, text, label);
    if (active) {
        drawList->AddLine({origin.x, origin.y + height + 1.0f}, {origin.x + width, origin.y + height + 1.0f}, color, 2.0f);
    }
    return pressed;
}

ImGuiTableColumnFlags HideWhenNarrow(float tableWidth, float minimumEm)
{
    const bool narrow = tableWidth < ImGui::GetFontSize() * minimumEm;
    return narrow ? ImGuiTableColumnFlags_Disabled : ImGuiTableColumnFlags_None;
}

/// @note X は保持している記録の順番であり、フレーム番号や経過秒ではない。
/// @see https://github.com/epezent/implot/blob/524f9fcd48d76c13fdf94c5ffbba8787a1ff7e39/implot.h ImPlotSpec と Setup API の契約。
void MemoryHistoryPlot(const char* plotId, const char* seriesLabel, const std::vector<float>& values,
    const ImVec2& size, MemoryHistoryState& memory)
{
    ImGui::Checkbox(LOC("Auto fit"), &memory.autoFit);
    ImGui::SetItemTooltip("%s", LOCT("Fits the whole history. Turn it off to zoom with the wheel and pan by dragging."));

    // ImPlot の既定の最小高さは 150 px。小さな領域にも収まるように下げる。
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotMinSize, ImVec2(1.0f, 1.0f));
    ImPlot::PushStyleVar(ImPlotStyleVar_PlotPadding, ImVec2(4.0f, 4.0f));
    ImPlot::PushStyleVar(ImPlotStyleVar_FitPadding, ImVec2(0.0f, 0.15f));
    if (ImPlot::BeginPlot(plotId, size, ImPlotFlags_NoLegend | ImPlotFlags_NoMouseText | ImPlotFlags_NoTitle)) {
        // 軸メニューの Auto-Fit と上のチェックボックスが、別々の状態を持たないようにする。
        const ImPlotAxisFlags axisFlags = ImPlotAxisFlags_NoMenus | (memory.autoFit ? ImPlotAxisFlags_AutoFit : ImPlotAxisFlags_None);
        ImPlot::SetupAxes(nullptr, "MB", axisFlags | ImPlotAxisFlags_NoTickLabels, axisFlags);
        ImPlot::SetupAxisLimitsConstraints(ImAxis_Y1, 0.0, DBL_MAX);
        ImPlot::SetupAxisZoomConstraints(ImAxis_X1, 1.0, DBL_MAX);
        if (memory.applyLimits && !memory.autoFit && memory.limits) {
            const auto& limits = *memory.limits;
            ImPlot::SetupAxesLimits(limits.X.Min, limits.X.Max, limits.Y.Min, limits.Y.Max, ImPlotCond_Always);
            memory.applyLimits = false;
        }

        ImPlotSpec lineSpec;
        lineSpec.LineColor = ImGui::GetStyleColorVec4(ImGuiCol_PlotLines);
        lineSpec.LineWeight = 1.5f;
        lineSpec.Marker = values.size() == 1u ? ImPlotMarker_Circle : ImPlotMarker_None;
        ImPlot::PlotLine(seriesLabel, values.data(), static_cast<int>(values.size()), 1.0, 0.0, lineSpec);
        memory.limits = ImPlot::GetPlotLimits();
        if (ImPlot::IsPlotHovered() && !values.empty()) {
            DrawMemorySampleTooltip(seriesLabel, values);
        }
        ImPlot::EndPlot();
    }
    ImPlot::PopStyleVar(3);
}

void MasterDetail(const std::function<void(const ImVec2&)>& drawTable, const std::function<void()>& drawDetails)
{
    const float font = ImGui::GetFontSize();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float detailWidth = std::clamp(available.x * 0.28f, font * 16.0f, font * 24.0f);
    const ImGuiChildFlags detailFlags = ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding;

    // 表の名前の列が読める幅を残せるときだけ、横に並べる。
    if (available.x - detailWidth - spacing >= font * 32.0f) {
        drawTable({available.x - detailWidth - spacing, available.y});
        ImGui::SameLine();
        if (ImGui::BeginChild("##details", {detailWidth, available.y}, detailFlags)) {
            drawDetails();
        }
        ImGui::EndChild();
        return;
    }

    const float detailHeight = (std::min)(font * 11.0f, available.y * 0.42f);
    drawTable({available.x, (std::max)(font * 6.0f, available.y - detailHeight - ImGui::GetStyle().ItemSpacing.y)});
    if (ImGui::BeginChild("##details", {available.x, detailHeight}, detailFlags)) {
        drawDetails();
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor::profilerview
