/// @file    AnalysisPanel_Widgets.cpp
/// @brief   Profiler 診断ビューが共有する履歴プロットと表セルの描画部品。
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

namespace analysisview {

/// @brief 採取済みの履歴を、軸の拡大・移動とサンプル値の確認に対応したグラフで表示する。
/// @note X は保持済みの採取順であり、実フレーム番号や経過秒を表さない。
/// @see https://github.com/epezent/implot/blob/524f9fcd48d76c13fdf94c5ffbba8787a1ff7e39/implot.h ImPlotSpec と Setup API の契約。
void DrawAnalysisHistoryPlot(const char* plotId, const char* seriesLabel, const char* unit,
                             const std::vector<float>& values, const ImVec2& size, bool& autoFit,
                             const std::vector<RenderingSample>* gpuSamples,
                             MemoryHistoryState* memory)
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

/// @note 比例フォントでも小数点の位置を縦に揃え、桁の大小を比較できるよう右寄せにする。
void AnalysisTextRight(const char* text, ImU32 color)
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

} // namespace analysisview

} // namespace fbzz::editor
