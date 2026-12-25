/// @file    ProfilerView_Timeline.cpp
/// @brief   メインスレッドの処理を時間軸に並べて出す、CPU タブの時間軸表示。
/// @author  Hasegawa Jin
/// @date    2026-10-03

#include "ProfilerViewInternal.hpp"

#include <Editor/UI/Localization.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr double MIN_SPAN_MS = 0.02; ///< 拡大の限界。見えている幅をこれより狭くしない [ms]。
constexpr double WHEEL_ZOOM = 0.8; ///< ホイール 1 目盛りで、見えている幅に掛ける倍率。
constexpr float CLICK_DRAG_LIMIT = 4.0f; ///< これより動かしたら、クリックではなくドラッグとみなす [px]。

/// @brief 描画中に使う、時刻と画面の位置の対応。
struct TimelineScale {
    ImRect area; ///< 区間を描く範囲。
    double beginMs = 0.0; ///< 左端の時刻 [ms]。
    double spanMs = 1.0; ///< 見えている幅 [ms]。

    [[nodiscard]] float X(double ms) const { return area.Min.x + area.GetWidth() * static_cast<float>((ms - beginMs) / spanMs); }
    [[nodiscard]] double Ms(float x) const { return beginMs + spanMs * static_cast<double>((x - area.Min.x) / area.GetWidth()); }
};

/// @brief 目盛りの間隔を、1・2・5 の並びから選ぶ [ms]。
double TickStep(double spanMs)
{
    const double rough = spanMs / 8.0;
    const double magnitude = std::pow(10.0, std::floor(std::log10(rough)));
    for (const double factor : {1.0, 2.0, 5.0}) {
        if (magnitude * factor >= rough) {
            return magnitude * factor;
        }
    }
    return magnitude * 10.0;
}

/// @brief 上端に時刻の目盛りを描く。
void DrawTicks(const TimelineScale& scale, float top)
{
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const double step = TickStep(scale.spanMs);
    const ImU32 line = EditorTheme::ColorU32(ThemeColor::Border, 0.7f);
    const ImU32 text = EditorTheme::ColorU32(ThemeColor::TextMuted);
    for (double ms = std::ceil(scale.beginMs / step) * step; ms <= scale.beginMs + scale.spanMs; ms += step) {
        const float x = scale.X(ms);
        drawList->AddLine({x, top}, {x, scale.area.Max.y}, line);
        char label[32];
        std::snprintf(label, sizeof(label), step < 0.1 ? "%.2f" : "%.1f", ms);
        drawList->AddText({x + 3.0f, top}, text, label);
    }
}

/// @brief ホイールで拡大し、ドラッグで動かす。
/// @return クリックされたら true。ドラッグの終わりは含めない。
bool HandleTimelineInput(TimelineViewState& view, const TimelineScale& scale, double frameMs)
{
    const ImGuiIO& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && io.MouseWheel != 0.0f) {
        // カーソルの下の時刻を動かさずに拡大する。
        const double anchorMs = scale.Ms(io.MousePos.x);
        const double spanMs = std::clamp(scale.spanMs * std::pow(WHEEL_ZOOM, static_cast<double>(io.MouseWheel)), MIN_SPAN_MS, frameMs);
        const double anchorRatio = (anchorMs - scale.beginMs) / scale.spanMs;
        view.spanMs = spanMs;
        view.beginMs = anchorMs - spanMs * anchorRatio;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, CLICK_DRAG_LIMIT)) {
        view.spanMs = scale.spanMs;
        view.beginMs -= static_cast<double>(io.MouseDelta.x / scale.area.GetWidth()) * scale.spanMs;
        ImGui::SetScrollY(ImGui::GetScrollY() - io.MouseDelta.y);
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        view = {};
        return false;
    }
    if (view.spanMs > 0.0) {
        view.beginMs = std::clamp(view.beginMs, 0.0, (std::max)(0.0, frameMs - view.spanMs));
    }

    const ImVec2 dragged = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
    return ImGui::IsItemDeactivated() && std::abs(dragged.x) + std::abs(dragged.y) < CLICK_DRAG_LIMIT;
}

} // namespace

void DrawProfilerTimeline(ProfilerViewState& st, const PerformanceCapture& frame, const ImVec2& size, double budgetMs)
{
    if (!ImGui::BeginChild("##timeline", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::EndChild();
        return;
    }
    const auto& tree = st.profTree;
    int maxDepth = 0;
    double frameMs = (std::max)(frame.cpuFrameElapsedMs, 0.001);
    for (size_t index = 0; index < frame.samples.size() && index < tree.sampleNodes.size(); ++index) {
        const auto& sample = frame.samples[index];
        if (!sample.startAvailable || tree.sampleNodes[index] < 0) {
            continue;
        }
        maxDepth = (std::max)(maxDepth, tree.nodes[static_cast<size_t>(tree.sampleNodes[index])].depth);
        frameMs = (std::max)(frameMs, sample.startOffsetMs + sample.inclusiveMs);
    }

    // 目盛りの下に、呼び出しの深さごとの段を並べる。
    const float rowHeight = ImGui::GetTextLineHeight() + 4.0f;
    const float tickHeight = ImGui::GetTextLineHeight() + 4.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 1.0f);
    const float height = (std::max)(ImGui::GetContentRegionAvail().y, tickHeight + rowHeight * static_cast<float>(maxDepth + 1));
    ImGui::InvisibleButton("##timelineArea", {width, height});

    TimelineScale scale{ImRect(origin, {origin.x + width, origin.y + height}), st.timeline.beginMs, st.timeline.spanMs};
    if (scale.spanMs <= 0.0) {
        scale.beginMs = 0.0;
        scale.spanMs = frameMs;
    }
    const bool clicked = HandleTimelineInput(st.timeline, scale, frameMs);
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    ImDrawList* drawList = ImGui::GetWindowDrawList();

    // 1 px に満たない区間が何千も並ぶことがある。同じ段の同じ位置へは 1 本だけ描く。
    std::vector<float> drawnTo(static_cast<size_t>(maxDepth) + 1, scale.area.Min.x - 1.0f);
    int hoveredSample = -1;
    for (size_t index = 0; index < frame.samples.size() && index < tree.sampleNodes.size(); ++index) {
        const auto& sample = frame.samples[index];
        const int nodeIndex = tree.sampleNodes[index];
        if (!sample.startAvailable || nodeIndex < 0) {
            continue;
        }
        const auto& node = tree.nodes[static_cast<size_t>(nodeIndex)];
        const float left = (std::max)(scale.X(sample.startOffsetMs), scale.area.Min.x);
        const float right = (std::min)(scale.X(sample.startOffsetMs + sample.inclusiveMs), scale.area.Max.x);
        float& covered = drawnTo[static_cast<size_t>(node.depth)];
        if (right < scale.area.Min.x || left > scale.area.Max.x || (std::max)(right, left + 1.0f) <= covered) {
            continue;
        }
        covered = (std::max)(right, left + 1.0f);

        const float top = scale.area.Min.y + tickHeight + rowHeight * static_cast<float>(node.depth);
        const ImRect box({left, top}, {(std::max)(right - 1.0f, left + 1.0f), top + rowHeight - 1.0f});
        const bool matches = st.filter.Matches(node.name, node.category.id);
        const ImU32 alpha = matches ? 215u : 45u;
        drawList->AddRectFilled(box.Min, box.Max, (node.category.color & ~IM_COL32_A_MASK) | (alpha << IM_COL32_A_SHIFT), 2.0f);
        if (st.filter.selectedKey == node.key) {
            drawList->AddRect(box.Min, box.Max, EditorTheme::ColorU32(ThemeColor::Text), 2.0f, 0, 2.0f);
        }
        if (box.GetWidth() > ImGui::GetFontSize() * 2.0f) {
            const ImVec4 clip(box.Min.x + 3.0f, box.Min.y, box.Max.x - 2.0f, box.Max.y);
            const ImU32 ink = matches ? IM_COL32(10, 14, 20, 255) : EditorTheme::ColorU32(ThemeColor::TextFaint);
            drawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), {clip.x, box.Min.y + 1.0f}, ink, node.name, nullptr, 0.0f, &clip);
        }
        if (hovered && box.Contains(mouse)) {
            hoveredSample = static_cast<int>(index);
        }
    }

    // 目盛りはスクロールしても上端に残す。
    const float tickTop = (std::max)(scale.area.Min.y, ImGui::GetWindowPos().y);
    drawList->AddRectFilled({scale.area.Min.x, tickTop}, {scale.area.Max.x, tickTop + tickHeight}, EditorTheme::ColorU32(ThemeColor::Canvas, 0.9f));
    DrawTicks(scale, tickTop);
    const float budgetX = scale.X(budgetMs);
    if (budgetX >= scale.area.Min.x && budgetX <= scale.area.Max.x) {
        drawList->AddLine({budgetX, tickTop}, {budgetX, scale.area.Max.y}, EditorTheme::ColorU32(ThemeColor::Danger, 0.8f), 1.5f);
    }

    if (hoveredSample >= 0) {
        const auto& sample = frame.samples[static_cast<size_t>(hoveredSample)];
        const auto& node = tree.nodes[static_cast<size_t>(tree.sampleNodes[static_cast<size_t>(hoveredSample)])];
        ImGui::SetTooltip(LOCT("%s\n%.3f ms, starts at %.3f ms\nWheel: zoom   Drag: move   Double-click: whole frame"), node.name,
            sample.inclusiveMs, sample.startOffsetMs);
        if (clicked) {
            st.filter.selectedKey = node.key;
            st.filter.selectedLabel = node.name;
        }
    } else if (clicked) {
        st.filter.selectedKey.clear();
        st.filter.selectedLabel.clear();
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor::profilerview
