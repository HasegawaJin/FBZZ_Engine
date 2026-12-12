/// @file    ViewportStatsOverlay.cpp
/// @brief   ビューポート左下へ重ねるフレーム統計 HUD。
/// @author  Hasegawa Jin
/// @date    2026-08-24
///
/// @note パス別の内訳と GPU パス履歴は Analysis > Rendering に表示する。
#include "ViewportCommon.hpp"
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/Diagnostics/Performance/FrameTimeGraph.hpp>
#include <Profiler/AnalysisProfilerGpu.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <algorithm>

namespace fbzz::editor {

namespace {

/// @note カリング要因の識別色。内訳の対応は Analysis 側で読む前提で、ここでは割合だけ見せる。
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
void FormatCount(char* buf, size_t size, uint64_t value)
{
    if (value >= 1000000) {
        std::snprintf(buf, size, "%.2fM", static_cast<double>(value) / 1000000.0);
    } else if (value >= 10000) {
        std::snprintf(buf, size, "%.1fK", static_cast<double>(value) / 1000.0);
    } else {
        std::snprintf(buf, size, "%llu", static_cast<unsigned long long>(value));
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
    if (x > origin.x + 0.5f)
        dl->AddLine({ x, origin.y }, { x, origin.y + height },
                    EditorTheme::ColorU32(ThemeColor::Canvas), 1.0f);
}

} // namespace

void DrawStatsOverlay(EditorContext& ctx, const char* windowId,
    const renderer::RenderDebugOverlay::RenderStats& stats, const renderer::GpuProfilerSnapshot& gpu,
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
    ImGui::SetNextWindowSize({ fontH * 16.5f, 0.0f }, ImGuiCond_Always);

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
        char buf[32];
        char value[48];

        // フレーム時間は Analysis > Rendering と同じ部品・同じ履歴で描く。
        widgets::FrameTimeHero(targetMs);
        widgets::FrameTimeGraph(targetMs, fontH * 1.7f);
        // パスの合計は非同期の取得元を保ち、GPU のフレーム合計の代わりには使わない。
        const auto summary = detail::SummarizeGpuDisplay(gpu, frame);
        if (summary.totalAvailable) {
            std::snprintf(value, sizeof(value), "%.2f", summary.totalMs);
            StatRow("GPU frame total", value, EditorTheme::Color(ThemeColor::Text), "ms");
        } else {
            StatRow("GPU frame total", "unavailable", EditorTheme::Color(ThemeColor::TextMuted));
        }
        if (summary.passSumAvailable) {
            std::snprintf(value, sizeof(value), "%.2f%s", summary.passSumMs, summary.partial ? " partial" : "");
            StatRow("GPU pass sum", value, EditorTheme::Color(summary.partial ? ThemeColor::Warning : ThemeColor::Text), "ms");
        } else {
            StatRow("GPU pass sum", gpu.supported ? "unavailable" : "unsupported", EditorTheme::Color(ThemeColor::TextMuted));
        }
        if (summary.ageAvailable) {
            std::snprintf(value, sizeof(value), "%llu-%llu", static_cast<unsigned long long>(summary.youngestAge),
                static_cast<unsigned long long>(summary.oldestAge));
            StatRow("GPU sample age", value, EditorTheme::Color(ThemeColor::TextMuted), "frames");
        } else {
            StatRow("GPU sample age", "unavailable", EditorTheme::Color(ThemeColor::TextMuted));
        }
        if (gpu.supported && gpu.available) {
            std::snprintf(value, sizeof(value), "%llu", static_cast<unsigned long long>(gpu.physicalFrameSerial));
            StatRow("GPU physical frame", value, EditorTheme::Color(ThemeColor::TextMuted));
        } else {
            StatRow("GPU physical frame", "unavailable", EditorTheme::Color(ThemeColor::TextMuted));
        }

        // 視点を動かすたびに動く 3 つ。ここだけは絵を見ながら追う価値がある。
        // 個数を GPU が決める間接描画を数えられなかったフレームは、三角形数・頂点数がその分を含まない下限なので、行の名前で示す。
        const bool gpuDeterminedDraws = stats.gpuDeterminedDrawCalls > 0;
        std::snprintf(value, sizeof(value), "%d", stats.drawCalls);
        StatRow("Draw calls", value, EditorTheme::Color(ThemeColor::Text));
        FormatCount(value, sizeof(value), static_cast<uint64_t>(std::max(stats.triangleCount, 0)));
        StatRow(gpuDeterminedDraws ? "Triangles (known)" : "Triangles", value, EditorTheme::Color(ThemeColor::Text));
        FormatCount(value, sizeof(value), static_cast<uint64_t>(std::max(stats.vertexCount, 0)));
        StatRow(gpuDeterminedDraws ? "Vertices (known)" : "Vertices", value, EditorTheme::Color(ThemeColor::Text));
        if (gpuDeterminedDraws) {
            std::snprintf(value, sizeof(value), "%d", stats.gpuDeterminedDrawCalls);
            StatRow("GPU-sized draws", value, EditorTheme::Color(ThemeColor::TextMuted));
        }

        // GPU で判定した候補の除外数は、統計のために CPU で同じ規則で見積もった値。CPU で判定した分だけか、見積もりを含むかを行の名前で分ける。
        const bool estimated = stats.gpuVisibilityEstimatedObjects > 0;
        FormatCount(value, sizeof(value), static_cast<uint64_t>(stats.frustumCulled));
        StatRow(estimated ? "Frustum (CPU + est.)" : "Frustum (CPU)", stats.frustumCullingEnabled ? value : "Off",
                EditorTheme::Color(ThemeColor::Text));
        FormatCount(value, sizeof(value), static_cast<uint64_t>(stats.occlusionCulled));
        StatRow(estimated ? "Occlusion (CPU + est.)" : "Occlusion (CPU)", stats.occlusionCullingEnabled ? value : "Off",
                EditorTheme::Color(ThemeColor::Text));
        if (estimated) {
            FormatCount(value, sizeof(value), static_cast<uint64_t>(stats.gpuVisibilityEstimatedObjects));
            StatRow("GPU-culled, CPU est.", value, EditorTheme::Color(ThemeColor::TextMuted));
        }

        const int culled[4] = { stats.frustumCulled, stats.occlusionCulled,
                                stats.distanceCulled, stats.smallObjectCulled };
        const int totalCulled = culled[0] + culled[1] + culled[2] + culled[3];
        const float cullRate  = stats.totalObjects > 0
            ? static_cast<float>(totalCulled) / static_cast<float>(stats.totalObjects) * 100.0f
            : 0.0f;

        std::snprintf(value, sizeof(value), "%.0f%%", cullRate);
        std::snprintf(buf, sizeof(buf), "of %d", stats.totalObjects);
        StatRow(stats.gpuVisibilityUnknownObjects>0 ? "Culled (known)" : "Culled", value,
                (cullRate >= 50.0f) ? EditorTheme::Color(ThemeColor::Success)
              : (cullRate >= 30.0f) ? EditorTheme::Color(ThemeColor::Warning)
                                    : EditorTheme::Color(ThemeColor::TextMuted),
                buf);
        // 残りの色は実描画を表すため、GPU 未確定候補があるフレームはバーを出さない。
        if (stats.gpuVisibilityUnknownObjects==0) {
            CullBar(culled, 4, stats.totalObjects, fontH * 0.4f);
        }
        if (stats.gpuVisibilityUnknownObjects>0) {
            FormatCount(value, sizeof(value), static_cast<uint64_t>(stats.gpuVisibilityUnknownObjects));
            StatRow("GPU visibility unknown", value, EditorTheme::Color(ThemeColor::TextMuted));
        }
        // 視錐台を CPU と GPU のどちらで判定したときも、同じメッシュ判定パスの CPU と GPU の時間を並べて比べる。
        if (stats.meshCullCpuMs >= 0.0) {
            std::snprintf(value, sizeof(value), "%.3f", stats.meshCullCpuMs);
            StatRow("Mesh cull CPU", value, EditorTheme::Color(ThemeColor::Text), "ms");
            const auto pass = std::find_if(gpu.passes.begin(), gpu.passes.end(),
                [](const auto& entry) { return entry.name == renderer::CULL_OCCLUDED_MESHES; });
            if (pass != gpu.passes.end() && pass->available) {
                std::snprintf(value, sizeof(value), "%.3f", pass->gpuMs);
                StatRow("Mesh cull GPU", value, EditorTheme::Color(ThemeColor::Text), "ms");
            } else {
                StatRow("Mesh cull GPU", "unavailable", EditorTheme::Color(ThemeColor::TextMuted));
            }
        }
    }
    ImGui::End();

    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(2);
}

} // namespace fbzz::editor
