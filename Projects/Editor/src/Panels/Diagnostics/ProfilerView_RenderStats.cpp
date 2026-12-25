/// @file    ProfilerView_RenderStats.cpp
/// @brief   描画統計タブ (描画数・カリング・バリア・描画グラフの構成) の描画。
/// @author  Hasegawa Jin
/// @date    2026-10-03

#include "ProfilerViewInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Graphics/Frame/Culling/GpuHiZ.hpp>
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr size_t PLAN_PREVIEW_LIMIT = 1024 * 1024; ///< 描画グラフの構成を画面に出す文字数の上限 [byte]。

/// @brief 三角形数などの桁を読みやすいよう、整数に 3 桁区切りを付ける。
std::string FormatCount(std::uint64_t value)
{
    std::string digits = std::to_string(value);
    for (size_t position = digits.size(); position > 3;) {
        position -= 3;
        digits.insert(position, ",");
    }
    return digits;
}

std::string FormatCount(int value)
{
    return FormatCount(static_cast<std::uint64_t>((std::max)(0, value)));
}

/// @brief 名前と数の 1 行を出す。ホバーで説明を出す。
void CountRow(const char* label, const std::string& value, const char* tooltip = nullptr)
{
    ImGui::BeginGroup();
    KeyValueRow(LOCT(label), value.c_str());
    ImGui::EndGroup();
    if (tooltip != nullptr) {
        ImGui::SetItemTooltip("%s", LOCT(tooltip));
    }
}

/// @brief 数に、候補全体に対する割合を添える。
std::string WithShare(int value, int total)
{
    if (total <= 0) {
        return FormatCount(value);
    }
    char share[24];
    std::snprintf(share, sizeof(share), "  (%.0f%%)", static_cast<double>(value) * 100.0 / static_cast<double>(total));
    return FormatCount(value) + share;
}

void DrawDrawingStats(const renderer::RenderDebugStats& stats)
{
    ImGui::SeparatorText(LOC("Drawing"));
    // 個数を GPU が決める描画を数えられなかったフレームでは、三角形数と頂点数はその分を含まない下限になる。
    const bool partial = stats.gpuDeterminedDrawCalls > 0;
    CountRow("Draw calls", FormatCount(stats.drawCalls));
    CountRow(partial ? "Triangles (at least)" : "Triangles", FormatCount(stats.triangleCount));
    CountRow(partial ? "Vertices (at least)" : "Vertices", FormatCount(stats.vertexCount));
    if (partial) {
        CountRow("Draws sized by the GPU", FormatCount(stats.gpuDeterminedDrawCalls),
            "The GPU decides how many instances these draw, so their triangles are not counted. Turn on Stats in the viewport to estimate them.");
    }
    CountRow("Batches of instances", FormatCount(stats.instancedBatches), "How many draws covered several objects at once.");
    CountRow("Draws saved by batching", FormatCount(stats.instancedDrawsSaved), "Draw calls above already have these removed.");

    ImGui::SeparatorText(LOC("Shadow drawing"));
    CountRow("Draw calls", FormatCount(stats.shadowDrawCalls));
    CountRow("Triangles", FormatCount(stats.shadowTriangleCount));

    if (stats.skinningDispatchCount > 0 || stats.skinningVertexCount > 0) {
        ImGui::SeparatorText(LOC("Skinning"));
        CountRow("Vertices", FormatCount(stats.skinningVertexCount));
        CountRow("Dispatches", FormatCount(static_cast<std::uint64_t>(stats.skinningDispatchCount)));
        CountRow("Bone matrices sent", FormatCount(stats.skinningPaletteUploadBytes / 1024) + " KB");
    }
}

/// @brief メッシュの判定パスにかかった時間を、CPU と GPU で並べて出す。
void DrawMeshCullTimes(const renderer::RenderDebugSnapshot& snapshot)
{
    if (snapshot.renderStats.meshCullCpuMs < 0.0) {
        return;
    }
    char text[32];
    std::snprintf(text, sizeof(text), "%.3f ms", snapshot.renderStats.meshCullCpuMs);
    CountRow("Culling cost, CPU", text);
    const auto& passes = snapshot.gpuProfiler.passes;
    const auto pass = std::find_if(passes.begin(), passes.end(), [](const auto& entry) { return entry.name == renderer::CULL_OCCLUDED_MESHES; });
    if (pass != passes.end() && pass->available) {
        std::snprintf(text, sizeof(text), "%.3f ms", pass->gpuMs);
        CountRow("Culling cost, GPU", text);
    }
}

void DrawCullingStats(const renderer::RenderDebugSnapshot& snapshot)
{
    const auto& stats = snapshot.renderStats;
    const int total = stats.totalObjects;
    ImGui::SeparatorText(LOC("Culling"));
    CountRow("Objects before culling", FormatCount(total));
    CountRow(stats.gpuVisibilityUnknownObjects > 0 ? "Drawn (at least)" : "Drawn", WithShare(static_cast<int>(stats.KnownVisibleObjects()), total));
    // 判定を切っているときの «0 件» を、効いていて 0 件だったときと区別する。
    CountRow("Outside the view", stats.frustumCullingEnabled ? WithShare(stats.frustumCulled, total) : std::string(LOCT("Turned off")),
        "Includes estimates for objects the GPU judged.");
    CountRow("Hidden behind others", stats.occlusionCullingEnabled ? WithShare(stats.occlusionCulled, total) : std::string(LOCT("Turned off")));
    CountRow("Too far", WithShare(stats.distanceCulled, total));
    CountRow("Too small", WithShare(stats.smallObjectCulled, total));
    if (stats.gpuVisibilityEstimatedObjects > 0) {
        CountRow("Judged by the GPU, estimated", FormatCount(stats.gpuVisibilityEstimatedObjects),
            "The GPU judged these. The CPU repeated the same rules while Stats is shown, only to count them.");
    }
    if (stats.gpuVisibilityUnknownObjects > 0) {
        CountRow("Judged by the GPU, unknown", FormatCount(stats.gpuVisibilityUnknownObjects), "The result stays on the GPU and is not read back.");
    }
    DrawMeshCullTimes(snapshot);

    if (stats.particleEmitters > 0) {
        ImGui::SeparatorText(LOC("Particle drawing"));
        CountRow("Particle emitters", FormatCount(stats.particleEmitters));
        CountRow("Particles drawn", FormatCount(stats.particleVisible));
        CountRow("Emitters culled", FormatCount(stats.particleCulled));
        CountRow("Emitters over the limit", FormatCount(stats.particleBudgetDropped), "Some or all of their particles were not drawn because the limit was reached.");
    }
}

/// @brief バリアの数を、描画グラフの計画から出したものと、その外のものに分けて出す。
void DrawBarrierStats(const renderer::GpuBarrierStats& barriers)
{
    ImGui::SeparatorText(LOC("Barriers"));
    if (!barriers.available) {
        ImGui::TextDisabled("%s", LOCT("Not counted."));
        return;
    }
    const auto section = [](const char* label, const renderer::GpuBarrierTally& tally) {
        ImGui::TextUnformatted(LOCT(label));
        ImGui::Indent();
        CountRow("Transitions", FormatCount(static_cast<std::uint64_t>(tally.transitions)));
        CountRow("Aliasing", FormatCount(static_cast<std::uint64_t>(tally.aliasing)));
        CountRow("UAV", FormatCount(static_cast<std::uint64_t>(tally.uav)));
        CountRow("Discards", FormatCount(static_cast<std::uint64_t>(tally.discards)));
        CountRow("API calls", FormatCount(static_cast<std::uint64_t>(tally.calls)));
        ImGui::Unindent();
    };
    section("From the render graph", barriers.graph);
    section("Outside the render graph", barriers.outside);
    CountRow("Barrier method", barriers.enhanced ? "Enhanced Barriers" : "ResourceBarrier");
    if (barriers.undeclaredUses != 0) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), LOCT("Undeclared uses of graph resources: %u (see the log)"), barriers.undeclaredUses);
    }
}

/// @brief 描画パスごとの CPU 時間を、重い順に出す。
void DrawCpuPassTable(const renderer::RenderDebugSnapshot& snapshot)
{
    if (!ImGui::CollapsingHeader(LOC("CPU time per render pass"))) {
        return;
    }
    auto passes = snapshot.passTimings;
    std::stable_sort(passes.begin(), passes.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    const float height = ImGui::GetFontSize() * 14.0f;
    if (!ImGui::BeginTable("CpuPassTimes##Analysis", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter | ImGuiTableFlags_ScrollY, {0.0f, height})) {
        return;
    }
    ImGui::TableSetupColumn(LOC("Render pass"), ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("CPU ms", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();
    for (const auto& [name, ms] : passes) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(name.c_str());
        ImGui::TableNextColumn();
        CellMs(ms);
    }
    ImGui::EndTable();
}

/// @brief 描画グラフの構成テキストをプロジェクト配下へ保存する。
/// @param[in] text 保存する内容。
/// @param[out] outPath 保存したファイルのパス。
/// @return 保存できたら true。
/// @note 改修前後の比較用に時刻付きの名前で溜める。置き場は Git 対象外の Artifacts。
bool SaveRenderGraphPlan(const std::string& text, std::string& outPath)
{
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (projectRoot.empty()) {
        return false;
    }
    std::error_code error;
    const std::filesystem::path directory = std::filesystem::path(projectRoot) / "Artifacts" / "RenderGraph";
    std::filesystem::create_directories(directory, error);
    if (error) {
        return false;
    }

    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);
    const std::filesystem::path file = directory / ("plan-" + std::string(stamp) + ".txt");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) {
        return false;
    }
    out << text;
    if (!out) {
        return false;
    }
    outPath = file.string();
    return true;
}

/// @brief 描画グラフの実行順と割り当てを、差分を取れるテキストで出す。
void DrawRenderGraphPlan(ProfilerViewState& st, const std::string& plan)
{
    if (!ImGui::CollapsingHeader(LOC("Render graph plan"))) {
        return;
    }
    if (plan.empty()) {
        ImGui::TextDisabled("%s", LOCT("(No Plan has run yet)"));
        return;
    }
    if (ImGui::Button(LOC("Copy"))) {
        ImGui::SetClipboardText(plan.c_str());
        Toast::Success(LOCT("Copied the render graph plan to the clipboard"));
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Save"))) {
        std::string savedPath;
        if (SaveRenderGraphPlan(plan, savedPath)) {
            Toast::Success(LOCT("Saved the render graph plan to ") + savedPath);
        } else {
            Toast::Error(LOCT("Failed to save the render graph plan"));
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", icons::Or(icons::kInfo, "(?)"));
    ImGui::SetItemTooltip("%s", LOCT("Updates only on frames where the pass structure changed (measurements are not included).\n"
                                     "Save appends to <Project>/Artifacts/RenderGraph/plan-<datetime>.txt.\n"
                                     "Taking one before and after a change and comparing the diff\n"
                                     "extracts only the changes in execution order and aliasing."));

    // 読み取り専用の入力欄にして、差分のある所だけを範囲選択してコピーできるようにする。
    const size_t previewSize = (std::min)(plan.size(), PLAN_PREVIEW_LIMIT);
    if (st.renderPlanText.size() != previewSize || plan.compare(0, previewSize, st.renderPlanText) != 0) {
        st.renderPlanText.assign(plan, 0, previewSize);
    }
    if (previewSize != plan.size()) {
        ImGui::TextDisabled("%s", LOCT("Only the first 1 MB is shown. Copy and Save include everything."));
    }
    ImGui::InputTextMultiline("##renderPlanText", st.renderPlanText.data(), st.renderPlanText.size() + 1,
        {-FLT_MIN, ImGui::GetFontSize() * 16.0f}, ImGuiInputTextFlags_ReadOnly);
}

} // namespace

void DrawProfilerRenderStatsTab(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto frame = st.performance.selected;
    if (!frame) {
        return;
    }
    const auto& snapshot = frame->rendering;
    if (snapshot.width == 0 || snapshot.height == 0) {
        ImGui::TextDisabled("%s", LOCT("Nothing was drawn in this frame."));
        return;
    }
    if (ImGui::BeginChild("##renderStats")) {
        ImGui::TextDisabled(LOCT("%s, %u x %u"), LOCT(RenderViewName(snapshot.gpuCurrentView.viewId)), snapshot.width, snapshot.height);
        // 広いときは縦に積まず、項目のまとまりを横に並べて一目で見渡せるようにする。
        const int columns = std::clamp(static_cast<int>(ImGui::GetContentRegionAvail().x / (ImGui::GetFontSize() * 17.0f)), 1, 3);
        if (ImGui::BeginTable("RenderStatColumns##Analysis", columns, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX)) {
            ImGui::TableNextColumn();
            DrawDrawingStats(snapshot.renderStats);
            ImGui::TableNextColumn();
            DrawCullingStats(snapshot);
            ImGui::TableNextColumn();
            DrawBarrierStats(snapshot.gpuProfiler.barriers);
            ImGui::EndTable();
        }
        ImGui::Spacing();
        DrawCpuPassTable(snapshot);
        DrawRenderGraphPlan(st, snapshot.planDescription);
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor::profilerview
