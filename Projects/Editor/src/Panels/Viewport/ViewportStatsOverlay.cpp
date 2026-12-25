/// @file    ViewportStatsOverlay.cpp
/// @brief   ビューポート左下へ重ねるフレーム統計 HUD。
/// @author  Hasegawa Jin
/// @date    2026-08-24
///
/// @note 絵を見ながら追う値だけを置く。内訳と原因は Profiler の描画統計タブと GPU タブで調べる。
#include "ViewportCommon.hpp"
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/Diagnostics/Performance/FrameTimeGraph.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <algorithm>
#include <cstdio>

namespace fbzz::editor {

namespace {

/// @note カリング要因の識別色。内訳の対応は Profiler 側で読む前提で、ここでは割合だけ見せる。
ImU32 CullColor(int index)
{
    switch (index) {
    case 0:
        return EditorTheme::ColorU32(ThemeColor::Accent);
    case 1:
        return EditorTheme::ColorU32(ThemeColor::Secondary);
    case 2:
        return EditorTheme::ColorU32(ThemeColor::Info, 0.75f);
    default:
        return EditorTheme::ColorU32(ThemeColor::Warning);
    }
}

/// @note 桁が伸びても値の列幅が暴れないよう K / M へ丸める。
void FormatCount(char* buf, size_t size, int count)
{
    const double value = static_cast<double>((std::max)(count, 0));
    if (value >= 1000000.0) {
        std::snprintf(buf, size, "%.2fM", value / 1000000.0);
    } else if (value >= 10000.0) {
        std::snprintf(buf, size, "%.1fK", value / 1000.0);
    } else {
        std::snprintf(buf, size, "%.0f", value);
    }
}

/// @brief 1 行 = 左にラベル / 右端へ値 (+ 淡い単位)。
/// @note 旧実装はラベルを空白で埋めて桁を揃えていたが、UI フォントはプロポーショナルの Roboto
/// @note       なので値の頭が行ごとにずれる。右端で揃えれば桁数が変わっても数字の列が動かない。
void StatRow(const char* label, const char* value, const ImVec4& valueColor, const char* unit = nullptr)
{
    const float fontH  = ImGui::GetFontSize();
    const float gap    = fontH * 0.3f;
    const float rightX = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;

    ImGui::TextColored(EditorTheme::Color(ThemeColor::TextMuted), "%s", label);

    const float unitW = unit ? ImGui::CalcTextSize(unit).x + gap : 0.0f;
    ImGui::SameLine(0.0f, 0.0f);
    ImGui::SetCursorPosX(rightX - ImGui::CalcTextSize(value).x - unitW);
    ImGui::TextColored(valueColor, "%s", value);
    if (unit) {
        ImGui::SameLine(0.0f, gap);
        ImGui::TextColored(EditorTheme::Color(ThemeColor::TextFaint), "%s", unit);
    }
}

/// @note カリング内訳の積み上げバー。残りが実際に描いた分。
void CullBar(const int* culled, int count, int total, float height)
{
    const float  width  = ImGui::GetContentRegionAvail().x;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy({ width, height });

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, { origin.x + width, origin.y + height },
                      EditorTheme::ColorU32(ThemeColor::Field, 0.8f), 2.0f);
    if (total <= 0) {
        return;
    }

    float x = origin.x;
    for (int i = 0; i < count; ++i) {
        const float w = width * static_cast<float>(culled[i]) / static_cast<float>(total);
        if (w <= 0.0f) {
            continue;
        }
        dl->AddRectFilled({ x, origin.y }, { x + w, origin.y + height }, CullColor(i));
        x += w;
    }
    // 描画された分は溝の色のまま残し、境界だけ立てて「ここから先が実描画」を示す。
    if (x > origin.x + 0.5f) {
        dl->AddLine({ x, origin.y }, { x, origin.y + height },
                    EditorTheme::ColorU32(ThemeColor::Canvas), 1.0f);
    }
}

/// @brief GPU の時間を 1 行で出す。フレーム全体を測れないときは、描画パスだけの合計だと分かる名前にする。
void DrawGpuRow(const renderer::GpuProfilerSnapshot& gpu, uint64_t frame, float targetMs)
{
    const auto summary = detail::SummarizeGpuDisplay(gpu, frame);
    if (!summary.totalAvailable && !summary.passSumAvailable) {
        const char* reason = gpu.supported ? LOCT("measuring") : LOCT("not supported");
        StatRow("GPU", reason, EditorTheme::Color(ThemeColor::TextFaint));
        return;
    }
    const double ms = summary.totalAvailable ? summary.totalMs : summary.passSumMs;
    const bool over = ms > static_cast<double>(targetMs);
    char value[32];
    std::snprintf(value, sizeof(value), "%.2f", ms);
    StatRow(summary.totalAvailable ? "GPU" : LOCT("GPU (passes only)"), value,
        EditorTheme::Color(over ? ThemeColor::Danger : ThemeColor::Text), "ms");
}

/// @brief 描かずに済んだ物体の割合と、その内訳の帯を出す。
void DrawCullRows(const renderer::RenderDebugStats& stats, float barHeight)
{
    const int culled[4] = { stats.frustumCulled, stats.occlusionCulled, stats.distanceCulled, stats.smallObjectCulled };
    const int totalCulled = culled[0] + culled[1] + culled[2] + culled[3];
    const float cullRate = stats.totalObjects > 0
        ? static_cast<float>(totalCulled) / static_cast<float>(stats.totalObjects) * 100.0f : 0.0f;

    // GPU の判定結果を読み戻していない候補があるときは、分かっている分だけの下限になる。
    const bool partial = stats.gpuVisibilityUnknownObjects > 0;
    char value[32];
    char unit[32];
    std::snprintf(value, sizeof(value), partial ? "%.0f%%+" : "%.0f%%", cullRate);
    std::snprintf(unit, sizeof(unit), LOCT("of %d"), stats.totalObjects);
    StatRow(LOCT("Not drawn"), value, EditorTheme::Color(ThemeColor::Text), unit);
    // 残りの色は実描画を表すため、GPU 未確定候補があるフレームはバーを出さない。
    if (!partial) {
        CullBar(culled, 4, stats.totalObjects, barHeight);
    }
}

/// @brief 視錐台の判定を CPU と GPU のどちらでするかを比べている間だけ、両方の時間を並べる。
void DrawMeshCullRows(const renderer::RenderDebugStats& stats, const renderer::GpuProfilerSnapshot& gpu)
{
    if (stats.meshCullCpuMs < 0.0) {
        return;
    }
    char value[32];
    std::snprintf(value, sizeof(value), "%.3f", stats.meshCullCpuMs);
    StatRow(LOCT("Culling cost, CPU"), value, EditorTheme::Color(ThemeColor::Text), "ms");
    const auto pass = std::find_if(gpu.passes.begin(), gpu.passes.end(),
        [](const auto& entry) { return entry.name == renderer::CULL_OCCLUDED_MESHES; });
    if (pass != gpu.passes.end() && pass->available) {
        std::snprintf(value, sizeof(value), "%.3f", pass->gpuMs);
        StatRow(LOCT("Culling cost, GPU"), value, EditorTheme::Color(ThemeColor::Text), "ms");
    }
}

} // namespace

void DrawStatsOverlay(EditorContext& ctx, const char* windowId,
    const renderer::RenderDebugStats& stats, const renderer::GpuProfilerSnapshot& gpu,
    uint64_t frame)
{
    // 目標フレーム時間を「予算」として扱う。色分けもグラフの基準線もこれ 1 本に揃える。
    const int   targetFps = ctx.projectSettings.app.targetFps > 0 ? ctx.projectSettings.app.targetFps : 60;
    const float targetMs  = 1000.0f / static_cast<float>(targetFps);

    // 左下に配置 (タブバー・ツールバーと重ならないよう上マージンを考慮)。右上は ImGuizmo の
    // ビューキューブと重なりやすく、左下はほぼ空きスペースになるため視認性が高い。
    const float  fontH   = ImGui::GetFontSize();
    const float  margin  = fontH * 0.7f;
    const ImVec2 winPos  = ImGui::GetWindowPos();
    const ImVec2 winSize = ImGui::GetWindowSize();
    ImGui::SetNextWindowPos({ winPos.x + margin, winPos.y + winSize.y - margin },
                            // pivot: 左下
                            ImGuiCond_Always, { 0.0f, 1.0f });
    ImGui::SetNextWindowSize({ fontH * 14.5f, 0.0f }, ImGuiCond_Always);

    ImVec4 panelBg = EditorTheme::Color(ThemeColor::Surface);
    panelBg.w      = 0.85f;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, panelBg);
    ImGui::PushStyleColor(ImGuiCol_Border, EditorTheme::Color(ThemeColor::Border));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { fontH * 0.8f, fontH * 0.6f });
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 0.0f, fontH * 0.18f });

    constexpr ImGuiWindowFlags kOverlayFlags =
        ImGuiWindowFlags_NoDecoration |
        ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings |
        ImGuiWindowFlags_NoDocking |
        ImGuiWindowFlags_NoInputs |
        ImGuiWindowFlags_NoFocusOnAppearing;

    if (ImGui::Begin(windowId, nullptr, kOverlayFlags)) {
        widgets::FrameTimeHero(targetMs);
        widgets::FrameTimeGraph(targetMs, fontH * 1.7f);
        DrawGpuRow(gpu, frame, targetMs);

        // 個数を GPU が決める間接描画を数えられなかったフレームは、三角形数がその分を含まない下限になる。
        char value[32];
        FormatCount(value, sizeof(value), stats.drawCalls);
        StatRow(LOCT("Draw calls"), value, EditorTheme::Color(ThemeColor::Text));
        FormatCount(value, sizeof(value), stats.triangleCount);
        StatRow(stats.gpuDeterminedDrawCalls > 0 ? LOCT("Triangles (at least)") : LOCT("Triangles"), value, EditorTheme::Color(ThemeColor::Text));
        DrawCullRows(stats, fontH * 0.4f);
        if (ctx.gpuFrustumCulling) {
            DrawMeshCullRows(stats, gpu);
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

} // namespace fbzz::editor
