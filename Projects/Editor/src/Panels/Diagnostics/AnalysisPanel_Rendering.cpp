/// @file    AnalysisPanel_Rendering.cpp
/// @brief   Rendering タブ (描画統計・GPU パス表・RenderGraph 構成テキスト) の描画。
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
#include <Editor/UI/Localization.hpp>

#include <Core/Memory/MemorySystem.hpp>
#include <Engine/Core/Concurrency/TaskSystem.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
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

void DrawSelectedFrameTime(ProfilerViewState& st, ProfilerHistoryStore& store, float targetMs, float height)
{
    const auto& selected = store.Performance().selected;
    if (!selected) {
        ImGui::TextDisabled("No completed Performance capture.");
        return;
    }
    ImGui::TextColored(widgets::FrameBudgetColor(static_cast<float>(selected->cpuFrameElapsedMs), targetMs),
        "Main thread frame elapsed %.3f ms", selected->cpuFrameElapsedMs);
    if (selected->wallFrameIntervalAvailable) {
        ImGui::Text("Measured frame interval %.3f ms", selected->wallFrameIntervalMs);
    } else {
        ImGui::TextDisabled("Measured frame interval unavailable.");
    }
    if (!st.profHistory.elapsedMs.empty()) {
        const std::vector<float> values(st.profHistory.elapsedMs.begin(), st.profHistory.elapsedMs.end());
        DrawAnalysisHistoryPlot("##cpuElapsedHistory", "Main thread frame elapsed (includes waits)", "ms", values,
                                {-FLT_MIN, height}, st.profHistory.elapsedAutoFit);
    }
}

/// @brief RenderGraph の構成テキストをプロジェクト配下へ保存する。
/// @note 改修前後の比較用にタイムスタンプ付きで蓄積し、Git 対象外の Artifacts へ置く。
bool SaveRenderGraphPlan(const std::string& text, std::string& outPath)
{
    const std::string projectRoot = asset::AssetDatabase::ProjectRoot();
    if (projectRoot.empty()) {
        return false;
    }

    std::error_code ec;
    const std::filesystem::path dir =
        std::filesystem::path(projectRoot) / "Artifacts" / "RenderGraph";
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return false;
    }

    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    char stamp[32];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &local);

    const std::filesystem::path file = dir / ("plan-" + std::string(stamp) + ".txt");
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

/// @note 三角形数などの桁数を比較しやすいよう、整数に 3 桁区切りを付ける。
const char* FormatAnalysisCount(std::uint64_t value, char (&buffer)[32])
{
    char digits[24];
    std::snprintf(digits, sizeof(digits), "%llu", static_cast<unsigned long long>(value));
    const std::size_t length = std::strlen(digits);
    std::size_t out = 0;
    for (std::size_t i = 0; i < length; ++i) {
        if (i > 0 && (length - i) % 3 == 0) {
            buffer[out++] = ',';
        }
        buffer[out++] = digits[i];
    }
    buffer[out] = '\0';
    return buffer;
}

/// @note RenderSystem の viewId は UI 描画先に 1 を足した値。0 は UI 描画先なし。
const char* RenderStatsViewName(std::uint64_t viewId)
{
    switch (viewId) {
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::GameViewport) + 1:
        return "Game View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::SceneViewport) + 1:
        return "Scene View";
    case static_cast<std::uint64_t>(scene::UIRenderTargetView::CanvasEditor) + 1:
        return "Canvas Editor";
    default:
        return "Render View";
    }
}

/// @brief DrawCall / ポリゴン / カリングの統計を表示する。
/// @note 左右 2 列: 縦 1 列だとスクロールが要り、下の GPU パス表が押し出されていた。
void DrawAnalysisRenderStats(const renderer::RenderDebugOverlay::RenderStats& stats)
{
    struct Item {
        const char*   label; ///< 項目の表示名。
        std::uint64_t value; ///< 項目の値。
        bool          percent;   ///< 描画対象オブジェクト数に対する割合を添えるか
        bool          enabled = true; ///< 選択できるなら true。
        const char*   tooltip = nullptr; ///< ホバー時の説明。なければ null。
    };
    const auto count = [](long long v) { return static_cast<std::uint64_t>((std::max)(0LL, v)); };
    const bool visibilityComplete=stats.gpuVisibilityUnknownObjects==0;
    const long long rendered=stats.KnownVisibleObjects();

    const Item geometry[] = {
        { "Draw calls",          count(stats.drawCalls),                                  false },
        { stats.gpuDeterminedDrawCalls > 0 ? "Triangles (known)" : "Triangles", count(stats.triangleCount), false },
        { stats.gpuDeterminedDrawCalls > 0 ? "Vertices (known)" : "Vertices", count(stats.vertexCount), false },
        { "GPU-sized draws",     count(stats.gpuDeterminedDrawCalls),                     false, true,
            "Indirect draws whose instance count is decided on the GPU and not counted in triangles. Show Stats to estimate them." },
        { "Skinning vertices",   static_cast<std::uint64_t>(stats.skinningVertexCount),   false },
        { "Skinning dispatches", static_cast<std::uint64_t>(stats.skinningDispatchCount), false },
        { "Skinning palette bytes", stats.skinningPaletteUploadBytes, false },
        { "Skinning palette uploads", static_cast<std::uint64_t>(stats.skinningPaletteUploads), false },
        // シャドウマップは同じジオメトリを光源視点で描き直す別コスト。カメラ統計に混ぜない。
        { "Shadow draw calls",   count(stats.shadowDrawCalls),                            false },
        { "Shadow triangles",    count(stats.shadowTriangleCount),                        false },
        // 束ねで «減った» 数なので、上の 2 つの draw calls は既に減った後の値。
        /// @see Docs/design/gpu-instancing.md
        { "Instanced batches",   count(stats.instancedBatches),                           false },
        { "Draws saved",         count(stats.instancedDrawsSaved),                        false },
    };
    const Item culling[] = {
        { "Objects (pre-cull)",  count(stats.totalObjects),      false },
        { visibilityComplete ? "Rendered" : "Known visible", count(rendered), true },
        { "GPU visibility unknown", count(stats.gpuVisibilityUnknownObjects), false, true,
            "GPU culling results are not read back." },
        { "Frustum culled (CPU)", count(stats.frustumCulled), true, stats.frustumCullingEnabled,
            "Includes CPU estimates for GPU-culled candidates (see GPU-culled, CPU est.)." },
        { "GPU-culled, CPU est.", count(stats.gpuVisibilityEstimatedObjects), false, true,
            "GPU-culled candidates counted again on the CPU with the same rules while Stats is shown." },
        { "Occlusion culled (CPU)", count(stats.occlusionCulled), true, stats.occlusionCullingEnabled },
        { "Distance culled",     count(stats.distanceCulled),    true  },
        { "Small object culled", count(stats.smallObjectCulled), true  },
    };
    constexpr std::size_t kGeometryCount = sizeof(geometry) / sizeof(geometry[0]);
    constexpr std::size_t kCullingCount  = sizeof(culling) / sizeof(culling[0]);

    const auto labelCell = [](const Item& item) {
        ImGui::TextUnformatted(item.label);
        if (item.tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", item.tooltip);
        }
    };
    const double totalObjects = static_cast<double>((std::max)(1, stats.totalObjects));
    const auto valueCell = [&](const Item& item) {
        if (!item.enabled) {
            AnalysisTextRight("Off");
            return;
        }
        char number[32];
        char text[64];
        FormatAnalysisCount(item.value, number);
        if (item.percent && stats.totalObjects > 0) {
            std::snprintf(text, sizeof(text), "%s  (%.0f%%)", number, static_cast<double>(item.value) * 100.0 / totalObjects);
        } else {
            std::snprintf(text, sizeof(text), "%s", number);
        }
        AnalysisTextRight(text);
    };

    constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuterH |
                                       ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
    const bool wide = ImGui::GetContentRegionAvail().x >= ImGui::GetFontSize() * 30.0f;
    if (wide) {
        if (!ImGui::BeginTable("RenderStats##Analysis", 4, kFlags)) {
            return;
        }
        ImGui::TableSetupColumn("Geometry", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("##geometryValue", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Culling", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("##cullingValue", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableHeadersRow();
        for (std::size_t r = 0; r < (std::max)(kGeometryCount, kCullingCount); ++r) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            if (r < kGeometryCount) {
                labelCell(geometry[r]);
            }
            ImGui::TableNextColumn();
            if (r < kGeometryCount) {
                valueCell(geometry[r]);
            }
            ImGui::TableNextColumn();
            if (r < kCullingCount) {
                labelCell(culling[r]);
            }
            ImGui::TableNextColumn();
            if (r < kCullingCount) {
                valueCell(culling[r]);
            }
        }
    } else {
        if (!ImGui::BeginTable("RenderStats##Analysis", 2, kFlags)) {
            return;
        }
        ImGui::TableSetupColumn("Item", ImGuiTableColumnFlags_WidthStretch, 1.3f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        const auto section = [&](const char* title, const Item* items, std::size_t n) {
            ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", title);
            ImGui::TableNextColumn();
            for (std::size_t i = 0; i < n; ++i) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                labelCell(items[i]);
                ImGui::TableNextColumn();
                valueCell(items[i]);
            }
        };
        section("Geometry", geometry, kGeometryCount);
        section("Culling", culling, kCullingCount);
    }
    ImGui::EndTable();
}

enum class AnalysisPassCol : int { Name, Gpu, Share, Source, Age, View, Status, Avg, Peak, Count };

void DrawGpuMetadata(const renderer::GpuProfilerViewMetadata& view, uint64_t physicalSerial, uint64_t deviceEpoch, bool physicalAvailable = true)
{
    if (physicalAvailable) ImGui::Text("Application %llu / physical %llu / device epoch %llu / view %llu",
        static_cast<unsigned long long>(view.applicationFrameSerial), static_cast<unsigned long long>(physicalSerial),
        static_cast<unsigned long long>(deviceEpoch), static_cast<unsigned long long>(view.viewId));
    else {
        ImGui::Text("Application %llu / view %llu", static_cast<unsigned long long>(view.applicationFrameSerial), static_cast<unsigned long long>(view.viewId));
    }
    ImGui::Text("Scene %llu / plan %llu / resource %llu / output %u:%u / %ux%u",
        static_cast<unsigned long long>(view.sceneGeneration), static_cast<unsigned long long>(view.planGeneration),
        static_cast<unsigned long long>(view.resourceEpoch), view.outputId, view.outputGeneration, view.width, view.height);
}

/// @brief 完了したフレームのバリアの数を、描画グラフの計画から出したものとグラフの外のものに分けて表示する。
void DrawBarrierCounts(const renderer::GpuBarrierStats& barriers)
{
    if (!barriers.available) {
        ImGui::TextDisabled("Barrier counts unavailable.");
        return;
    }
    const auto row = [](const char* label, const renderer::GpuBarrierTally& tally) {
        ImGui::Text("%s: %u transitions / %u aliasing / %u UAV / %u discards / %u calls", label, tally.transitions,
            tally.aliasing, tally.uav, tally.discards, tally.calls);
    };
    ImGui::Text("Barriers (%s)", barriers.enhanced ? "Enhanced Barriers" : "legacy ResourceBarrier");
    row("  Graph plan", barriers.graph);
    row("  Outside graph", barriers.outside);
    if (barriers.undeclaredUses != 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "  Undeclared uses of graph resources: %u (see log)", barriers.undeclaredUses);
    }
}

/// @note CPU パスにはビュー出自がないため、遅延 GPU 区間とは別表で表示する。
void DrawAnalysisGpuPasses(ProfilerViewState& st, const renderer::RenderDebugOverlay::Snapshot& snap, uint64_t cpuSerial)
{
    const auto& gpu = snap.gpuProfiler;
    const auto summary = detail::SummarizeGpuDisplay(gpu, cpuSerial);
    const float fontH = ImGui::GetFontSize();
    ImGui::BeginChild("##gpuCaptureSummary", {0.0f, fontH * 19.0f});
    ImGui::TextDisabled("Live values; sort refresh 100 ms. Retained rows expire after 120 application frames.");
    if (!profiler::Profiler::IsEnabled()) {
        ImGui::TextDisabled("Recording stopped; displaying retained captures.");
    }
    if (st.gpuRows.Limited()) {
        ImGui::TextDisabled("Display row limit reached (512 rows / 1 MiB); some rows omitted.");
    }
    if (st.renderHistory.budgetLimited) {
        ImGui::TextDisabled("GPU history reduced or skipped to its 2 MiB derived budget.");
    }
    ImGui::TextDisabled("CPU application frame %llu; CPU/GPU observations are not joined.", static_cast<unsigned long long>(cpuSerial));
    if (!gpu.supported) {
        ImGui::TextDisabled("GPU timestamps unsupported.");
    } else if (!gpu.available) {
        ImGui::TextDisabled("GPU sample unavailable; waiting for completion.");
    } else {
        ImGui::Text("GPU pass capture %s / %u recorded / %u dropped", summary.partial ? "partial" : "complete", gpu.recordedPassCount, gpu.droppedPassCount);
    }
    ImGui::TextDisabled("Current view context");
    DrawGpuMetadata(snap.gpuCurrentView, 0, 0, false);
    if (gpu.available) ImGui::Text("Completed GPU physical frame %llu / device epoch %llu",
        static_cast<unsigned long long>(gpu.physicalFrameSerial), static_cast<unsigned long long>(gpu.deviceEpoch));
    if (summary.totalAvailable) {
        ImGui::Text("GPU frame total %.3f ms", summary.totalMs);
    } else {
        ImGui::TextDisabled("GPU frame total unavailable.");
    }
    ImGui::TextDisabled("Measured pass sums may omit work or overlap; they do not measure the GPU frame total.");
    ImGui::TextDisabled("Same-name intervals with identical source metadata are summed; Avg/Peak use those per-source sums.");
    if (!gpu.preparationGpuTimeAvailable) {
        ImGui::TextDisabled("AS preparation GPU time unavailable.");
    }
    if (!gpu.perQueueGpuTimeAvailable) {
        ImGui::TextDisabled("Per-queue GPU totals unavailable.");
    }
    DrawBarrierCounts(gpu.barriers);
    ImGui::EndChild();

    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##renderPassFilter", "Filter passes...", st.renderingFilter.passFilter, sizeof(st.renderingFilter.passFilter));
    struct PassRow {
        detail::GpuPassGroup group; ///< GPU パスの集計。
        std::string key; ///< パスの識別キー。
        std::string rowKey; ///< 表の行の識別キー。
        double avgMs = 0.0; ///< 平均 GPU 時間 [ms]。
        double peakMs = 0.0; ///< 最大 GPU 時間 [ms]。
        bool hasHistory = false; ///< 履歴があるなら true。
        size_t partialHistoryCount = 0; ///< 履歴が欠けているフレーム数。
        bool retained = false; ///< 直近のフレームに出なかったが表示を保持しているなら true。
        uint64_t lastSeenFrame = 0; ///< 最後に観測したフレームの通し番号。
    };
    std::vector<PassRow> rows;
    const std::string filter(st.renderingFilter.passFilter);
    const double passSumMs = summary.passSumMs;
    double shownMs = 0.0;
    for (const auto& entry : st.gpuRows.Rows()) {
        const auto& value = entry.value;
        const auto& pass = value.source;
        if (!filter.empty() && !util::StringUtils::ContainsCI(pass.name, filter)) {
            continue;
        }
        PassRow row;
        row.group = {&pass, value.intervalCount, value.measuredIntervals, value.gpuMs, value.available, value.partial};
        row.key = value.seriesKey;
        row.rowKey = value.key;
        row.retained = !entry.present;
        row.lastSeenFrame = entry.lastSeenFrame;
        if (!row.retained && value.available) {
            shownMs += value.gpuMs;
        }
        if (const auto history = st.renderHistory.passGpuMs.find(row.key); history != st.renderHistory.passGpuMs.end() && !history->second.empty()) {
            row.hasHistory = true;
            for (const auto& sample : history->second) {
                row.avgMs += sample.ms;
                row.peakMs = (std::max)(row.peakMs, static_cast<double>(sample.ms));
                if (sample.partial) {
                    ++row.partialHistoryCount;
                }
            }
            row.avgMs /= static_cast<double>(history->second.size());
        }
        rows.push_back(std::move(row));
    }
    const float tableH = (std::max)(fontH * 8.0f, ImGui::GetContentRegionAvail().y - fontH * 12.0f);
    constexpr ImGuiTableFlags FLAGS = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_RowBg |
        ImGuiTableFlags_BordersOuter | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable;
    if (ImGui::BeginTable("GpuPasses##Analysis", static_cast<int>(AnalysisPassCol::Count), FLAGS, {0.0f, tableH})) {
        const ImGuiTableColumnFlags numeric = ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending;
        ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_NoHide, fontH * 12.0f, static_cast<ImGuiID>(AnalysisPassCol::Name));
        ImGui::TableSetupColumn("GPU sum ms", numeric | ImGuiTableColumnFlags_DefaultSort, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Gpu));
        ImGui::TableSetupColumn("% Pass Sum", numeric, fontH * 6.0f, static_cast<ImGuiID>(AnalysisPassCol::Share));
        ImGui::TableSetupColumn("Source frame", numeric, fontH * 7.0f, static_cast<ImGuiID>(AnalysisPassCol::Source));
        ImGui::TableSetupColumn("Age", numeric, fontH * 3.0f, static_cast<ImGuiID>(AnalysisPassCol::Age));
        ImGui::TableSetupColumn("View", numeric, fontH * 4.0f, static_cast<ImGuiID>(AnalysisPassCol::View));
        ImGui::TableSetupColumn("Status", ImGuiTableColumnFlags_WidthFixed, fontH * 8.0f, static_cast<ImGuiID>(AnalysisPassCol::Status));
        ImGui::TableSetupColumn("Avg sum ms", numeric, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Avg));
        ImGui::TableSetupColumn("Peak sum ms", numeric, fontH * 5.6f, static_cast<ImGuiID>(AnalysisPassCol::Peak));
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        if (auto* specs = ImGui::TableGetSortSpecs(); specs != nullptr && specs->SpecsCount > 0) {
            const auto column = static_cast<AnalysisPassCol>(specs->Specs[0].ColumnUserID);
            const bool descending = specs->Specs[0].SortDirection == ImGuiSortDirection_Descending;
            const auto value = [&](const PassRow& row) -> double {
                const auto& pass = *row.group.source;
                switch (column) {
                case AnalysisPassCol::Gpu:
                case AnalysisPassCol::Share:
                    return row.group.available ? row.group.gpuMs : -1.0;
                case AnalysisPassCol::Source:
                    return static_cast<double>(pass.metadata.applicationFrameSerial);
                case AnalysisPassCol::Age:
                    return row.group.available && pass.metadata.applicationFrameSerial != 0 && cpuSerial >= pass.metadata.applicationFrameSerial ? static_cast<double>(cpuSerial - pass.metadata.applicationFrameSerial) : -1.0;
                case AnalysisPassCol::View:
                    return static_cast<double>(pass.metadata.viewId);
                case AnalysisPassCol::Status:
                    return row.retained ? -1.0 : row.group.available ? row.group.partial ? 0.5 : 1.0
                                                                     : 0.0;
                case AnalysisPassCol::Avg:
                    return row.hasHistory ? row.avgMs : -1.0;
                case AnalysisPassCol::Peak:
                    return row.hasHistory ? row.peakMs : -1.0;
                default:
                    return 0.0;
                }
            };
            st.gpuOrder.Apply(rows, [](const PassRow& row) -> const std::string& { return row.rowKey; }, [&](const PassRow& a, const PassRow& b) {
                const int comparison = column == AnalysisPassCol::Name ? a.group.source->name.compare(b.group.source->name) :
                    value(a) < value(b) ? -1 : value(a) > value(b) ? 1 : 0;
                return descending ? comparison > 0 : comparison < 0;
            }, static_cast<int>(column) * 2 + static_cast<int>(descending), ImGui::GetTime() * 1000.0, specs->SpecsDirty);
            specs->SpecsDirty = false;
        }
        for (const auto& row : rows) {
            const auto& pass = *row.group.source;
            const bool available = row.group.available;
            const std::string label = pass.name + " (" + std::to_string(row.group.measuredIntervals) + "/"
                + std::to_string(row.group.intervalCount) + " intervals)###pass";
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(row.rowKey.c_str());
            if (ImGui::Selectable(label.c_str(), st.renderHistory.selectedPass == row.key, ImGuiSelectableFlags_SpanAllColumns)) {
                st.renderHistory.selectedPass = st.renderHistory.selectedPass == row.key ? std::string{} : row.key;
                st.renderHistory.selectedPassLabel = pass.name + " / same-name interval sum";
                st.renderHistory.autoFit = true;
            }
            ImGui::PopID();
            if (ImGui::IsItemHovered()) {
                ImGui::BeginTooltip();
                DrawGpuMetadata(pass.metadata, pass.physicalFrameSerial, pass.deviceEpoch);
                ImGui::Text("Sum of %zu / %zu measured intervals; history contains %zu partial capture sums.",
                    row.group.measuredIntervals, row.group.intervalCount, row.partialHistoryCount);
                ImGui::Text("Last new observation at CPU frame %llu / age %llu frames%s",
                    static_cast<unsigned long long>(row.lastSeenFrame), static_cast<unsigned long long>(cpuSerial - row.lastSeenFrame),
                    row.retained ? " / retained; no new observation" : "");
                ImGui::TextUnformatted("Separate GPU observation; no strict CPU/GPU join.");
                ImGui::EndTooltip();
            }
            ImGui::TableNextColumn();
            if (available && row.retained) {
                ImGui::TextDisabled("%.3f last", row.group.gpuMs);
            } else if (available) {
                AnalysisCellMs(row.group.gpuMs);
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            if (!row.retained && available && summary.passSumAvailable && passSumMs > 0.0) {
                AnalysisShareBar(row.group.gpuMs, passSumMs, IM_COL32(255, 170, 50, 255));
            } else {
                ImGui::TextDisabled("n/a");
            }
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(pass.metadata.applicationFrameSerial));
            ImGui::TableNextColumn();
            if (available && pass.metadata.applicationFrameSerial != 0 && cpuSerial >= pass.metadata.applicationFrameSerial) {
                ImGui::Text("%llu", static_cast<unsigned long long>(cpuSerial - pass.metadata.applicationFrameSerial));
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(pass.metadata.viewId));
            ImGui::TableNextColumn();
            if (row.retained) {
                ImGui::TextDisabled("retained / %llu frames", static_cast<unsigned long long>(cpuSerial - row.lastSeenFrame));
            } else if (!available) {
                ImGui::TextDisabled("unavailable");
            } else {
                const auto& current = snap.gpuCurrentView;
                auto expected = current;
                expected.applicationFrameSerial = pass.metadata.applicationFrameSerial;
                const bool compatible = pass.metadata.planGeneration != 0 && pass.metadata.applicationFrameSerial <= current.applicationFrameSerial && pass.metadata == expected;
                ImGui::Text("%s%s", compatible ? "view compatible" : "other context", row.group.partial ? " / partial sum" : "");
            }
            ImGui::TableNextColumn();
            if (row.hasHistory) {
                ImGui::Text("%.3f%s", row.avgMs, row.partialHistoryCount != 0 ? " *" : "");
            } else {
                ImGui::TextDisabled("unavailable");
            }
            ImGui::TableNextColumn();
            if (row.hasHistory) {
                ImGui::Text("%.3f%s", row.peakMs, row.partialHistoryCount != 0 ? " *" : "");
            } else {
                ImGui::TextDisabled("unavailable");
            }
        }
        ImGui::EndTable();
    }
    if (summary.passSumAvailable) ImGui::TextDisabled("Measured Pass Sum %.3f ms%s / shown %.3f ms / %zu measured / %zu unavailable intervals",
        passSumMs, summary.partial ? " (partial)" : "", shownMs, summary.measuredIntervals, summary.unavailableIntervals);
    else {
        ImGui::TextDisabled("Pass Sum unavailable.");
    }
    ImGui::TextDisabled("* Avg/Peak includes partial capture sums; hover the pass for its partial sample count.");
    ImGui::BeginChild("##gpuHistoryRegion", {0.0f, fontH * 8.0f});
    if (const auto history = st.renderHistory.passGpuMs.find(st.renderHistory.selectedPass);
        history != st.renderHistory.passGpuMs.end() && !history->second.empty()) {
        std::vector<float> values;
        values.reserve(history->second.size());
        double sum = 0.0;
        float peak = 0.0f;
        size_t partialSamples = 0;
        const auto plotSamples = detail::BuildGpuObservationPlot(history->second, st.renderHistory.observedFrames);
        for (const auto& sample : plotSamples) {
            values.push_back(sample.ms);
        }
        for (const auto& sample : history->second) {
            sum += sample.ms;
            peak = (std::max)(peak, sample.ms);
            if (sample.partial) {
                ++partialSamples;
            }
        }
        ImGui::Text("%s / %zu distinct GPU samples", st.renderHistory.selectedPassLabel.c_str(), history->second.size());
        ImGui::TextDisabled("Gaps mark captures without a new GPU measurement; retained values are not plotted as new samples.");
        if (partialSamples != 0) {
            ImGui::TextDisabled("History includes %zu partial capture sums; missing intervals are not filled with zero.", partialSamples);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("last measured %.3f  avg %.3f  peak %.3f ms", static_cast<double>(history->second.back().ms),
                             sum / static_cast<double>(history->second.size()), static_cast<double>(peak));
        ImGui::SameLine();
        if (ImGui::SmallButton("x##renderGraphClose")) {
            st.renderHistory.selectedPass.clear();
            st.renderHistory.autoFit = true;
        }
        DrawAnalysisHistoryPlot("##renderHistory", st.renderHistory.selectedPassLabel.c_str(), "ms", values,
                                {-FLT_MIN, fontH * 4.0f}, st.renderHistory.autoFit, &plotSamples);
    } else {
        if (!st.renderHistory.selectedPass.empty()) {
            ImGui::TextDisabled("Selected GPU series expired or has no measured history: %s", st.renderHistory.selectedPassLabel.c_str());
            if (ImGui::SmallButton("Clear selection##expiredGpu")) {
                st.renderHistory.selectedPass.clear();
            }
        } else {
            ImGui::TextDisabled("Select a GPU pass with retained measurements to plot its history.");
        }
    }
    ImGui::EndChild();
    if (ImGui::CollapsingHeader("CPU passes / separate observation")) {
        ImGui::TextDisabled("CPU view metadata unavailable; same-named GPU rows do not identify this CPU observation.");
        if (st.cpuPassRows.Limited()) {
            ImGui::TextDisabled("CPU pass display limited to 128 rows / 256 KiB.");
        }
        if (ImGui::BeginTable("CpuPasses##Analysis", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY,
            {0.0f, fontH * 8.0f})) {
            ImGui::TableSetupColumn("Pass");
            ImGui::TableSetupColumn("CPU ms");
            ImGui::TableSetupColumn("Observation");
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            for (const auto& entry : st.cpuPassRows.Rows()) {
                const auto& row = entry.value;
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(row.name.c_str());
                ImGui::TableNextColumn();
                if (!row.totalAvailable) {
                    ImGui::TextDisabled("unavailable");
                } else if (!entry.present) {
                    ImGui::TextDisabled("%.3f last", row.totalMs);
                } else {
                    AnalysisCellMs(row.totalMs);
                }
                ImGui::TableNextColumn();
                if (entry.present) {
                    ImGui::TextDisabled("%s", row.totalAvailable ? "measured" : "unavailable");
                } else {
                    ImGui::TextDisabled("missing / %llu frames", static_cast<unsigned long long>(cpuSerial - entry.lastSeenFrame));
                }
            }
            ImGui::EndTable();
        }
    }
}

} // namespace

void DrawPerformanceRendering(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;
    auto& history = store.Performance();
    bool recording = profiler::Profiler::IsEnabled();
    if (ImGui::Checkbox("Record", &recording)) {
        OpArgs args;
        args.Set("recording", recording);
        InvokeOperator(ctx, "profiler.performance.set_recording", args);
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Freeze", &history.frozen) && !history.frozen && !history.frames.empty()) {
        history.selected = history.frames.back();
    }
    ImGui::SameLine();
    if (ImGui::Button("Capture") && !history.frames.empty()) {
        history.selected = history.frames.back();
        history.frozen = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        store.ClearPerformance();
        st.profTree = {};
        st.profHistory = {};
        st.renderHistory = {};
        st.treeSource.reset();
        ClearDisplayRows(st);
        return;
    }
    if (!history.frames.empty()) {
        int index = static_cast<int>(history.frames.size() - 1);
        for (size_t i = 0; i < history.frames.size(); ++i) if (history.frames[i] == history.selected) index = static_cast<int>(i);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 16.0f);
        if (ImGui::SliderInt("Captured frame", &index, 0, static_cast<int>(history.frames.size() - 1))) {
            history.selected = history.frames[static_cast<size_t>(index)];
            history.frozen = true;
        }
    }
    SyncPerformanceView(st, store);
    SyncRenderingView(st, store);
    if (history.budgetBlocked) {
        ImGui::TextDisabled("History paused: retained snapshot budget reached.");
    }
    if (!history.selected) {
        ImGui::TextDisabled("No completed Performance capture.");
        return;
    }
    const auto selected = history.selected;
    const auto& snap = selected->rendering;
    const int targetFps = ctx.projectSettings.app.targetFps > 0 ? ctx.projectSettings.app.targetFps : 60;
    const float targetMs = 1000.0f / static_cast<float>(targetFps);
    const float fontH = ImGui::GetFontSize();
    ImGui::Text("Session %llu / application frame %llu", static_cast<unsigned long long>(selected->captureSessionId),
        static_cast<unsigned long long>(selected->applicationFrameSerial));
    ImGui::TextDisabled("CPU budget %.1f ms (%d fps)", targetMs, targetFps);
    DrawSelectedFrameTime(st, store, targetMs, fontH * 3.0f);
    ImGui::Spacing();

    if (snap.width != 0 && snap.height != 0) {
        const auto& view = snap.gpuCurrentView;
        ImGui::TextDisabled("Render stats: %s / application frame %llu", RenderStatsViewName(view.viewId),
            static_cast<unsigned long long>(view.applicationFrameSerial));
        DrawAnalysisRenderStats(snap.renderStats);
    } else {
        ImGui::TextDisabled("No render stats captured.");
    }

    // Profiler タブは CPU スコープのみ表示するため、GPU 負荷のボトルネックはここで可視化する。
    ImGui::Spacing();
    ImGui::SeparatorText("GPU passes");
    DrawAnalysisGpuPasses(st, snap, selected->applicationFrameSerial);

    // 画像から判別できない実行順・カリング・エイリアス割り当ての変更を、テキスト差分で比較できるようにする。
    ImGui::Spacing();
    if (ImGui::CollapsingHeader("Render graph plan")) {
        if (snap.planDescription.empty()) {
            ImGui::TextDisabled(LOCT("(No Plan has run yet)"));
        } else {
            if (ImGui::Button("Copy##renderPlan")) {
                ImGui::SetClipboardText(snap.planDescription.c_str());
                Toast::Success("Copied the render graph plan to the clipboard");
            }
            ImGui::SameLine();
            if (ImGui::Button("Save##renderPlan")) {
                std::string savedPath;
                if (SaveRenderGraphPlan(snap.planDescription, savedPath)) {
                    Toast::Success("Saved the render graph plan to " + savedPath);
                } else {
                    Toast::Error("Failed to save the render graph plan");
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(?)");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    LOCT("Updates only on frames where the pass structure changed (measurements are not included).\n"
                         "Save appends to <Project>/Artifacts/RenderGraph/plan-<datetime>.txt.\n"
                         "Taking one before and after a change and comparing the diff\n"
                         "extracts only the changes in execution order and aliasing."));
            }

            // 読み取り専用の入力欄: 差分箇所だけ範囲選択してコピーしたいため。TextUnformatted は全文コピーしかできない。
            constexpr size_t PREVIEW_LIMIT = 1024 * 1024;
            const size_t previewSize = (std::min)(snap.planDescription.size(), PREVIEW_LIMIT);
            if (st.renderPlanText.size() != previewSize || snap.planDescription.compare(0, previewSize, st.renderPlanText) != 0) {
                st.renderPlanText.assign(snap.planDescription, 0, previewSize);
            }
            if (previewSize != snap.planDescription.size()) {
                ImGui::TextDisabled("Preview limited to 1 MiB; Copy and Save retain the complete owned plan.");
            }
            ImGui::InputTextMultiline("##renderPlanText", st.renderPlanText.data(), st.renderPlanText.size() + 1,
                                      { -FLT_MIN, fontH * 16.0f }, ImGuiInputTextFlags_ReadOnly);
        }
    }
}

} // namespace fbzz::editor
