/// @file    ProfilerPanel.cpp
/// @brief   CPU・GPU・スクリプト・メモリ・描画統計を 1 つの画面で見る Profiler。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <Editor/Panels/Diagnostics/ProfilerPanel.hpp>

#include "ProfilerViewInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <string>

namespace fbzz::editor {

namespace {

/// @brief タブの表示名と、中身を描く関数の対応。
struct ProfilerTabEntry {
    ProfilerTab tab; ///< タブの識別子。
    const char* label; ///< 表示名。英語の原文。
    void (*draw)(EditorContext& ctx); ///< 中身を描く関数。
};

constexpr ProfilerTabEntry TABS[] = {
    {ProfilerTab::CPU, "CPU", &profilerview::DrawProfilerCpuTab},
    {ProfilerTab::GPU, "GPU", &profilerview::DrawProfilerGpuTab},
    {ProfilerTab::SCRIPTS, "Scripts", &profilerview::DrawProfilerScriptTab},
    {ProfilerTab::MEMORY, "Memory", &profilerview::DrawProfilerMemoryTab},
    {ProfilerTab::RENDER_STATS, "Render stats", &profilerview::DrawProfilerRenderStatsTab},
};

template<size_t Capacity>
void SetBuffer(char (&buffer)[Capacity], const std::string& value)
{
    std::snprintf(buffer, Capacity, "%s", value.c_str());
}

/// @brief まだ 1 フレームも計測していないときの案内を出す。
void DrawNoCapture(EditorContext& ctx)
{
    if (profiler::Profiler::IsEnabled()) {
        widgets::EmptyState(icons::Or(icons::kTimeline, nullptr), LOCT("Waiting for the first frame"));
        return;
    }
    const bool start = widgets::EmptyState(icons::Or(icons::kTimeline, nullptr), LOCT("Nothing is being recorded"),
        LOCT("Start recording to see where the frame time goes."), LOC("Start recording"));
    if (start) {
        OpArgs args;
        args.Set("recording", true);
        RunOperator(ctx, "profiler.performance.set_recording", args);
    }
}

} // namespace

ProfilerPanel::ProfilerPanel(std::shared_ptr<ProfilerViewState> view)
    : m_view(std::move(view))
{
}

void ProfilerPanel::OnLoadSettings(const EditorSettings& settings)
{
    const auto& saved = settings.profiler;
    auto& scripts = m_view->scripts;
    scripts.group = std::clamp(saved.scriptGroup, 0, 2);
    scripts.mode = std::clamp(saved.scriptMode, 0, 2);
    scripts.range = std::clamp(saved.scriptRange, 1, 240);
    SetBuffer(scripts.name, saved.scriptNameFilter);
    SetBuffer(scripts.type, saved.scriptTypeFilter);
    SetBuffer(scripts.instance, saved.scriptInstanceFilter);
    SetBuffer(scripts.callback, saved.scriptCallbackFilter);
    SetBuffer(scripts.scene, saved.scriptSceneFilter);
    profiler::Profiler::RequestRecording(saved.performanceRecording);
    scene::ScriptProfiler::RequestRecording(saved.scriptRecording);
}

void ProfilerPanel::OnSaveSettings(EditorSettings& settings) const
{
    auto& saved = settings.profiler;
    const auto& scripts = m_view->scripts;
    saved.scriptGroup = scripts.group;
    saved.scriptMode = scripts.mode;
    saved.scriptRange = scripts.range;
    saved.scriptNameFilter = scripts.name;
    saved.scriptTypeFilter = scripts.type;
    saved.scriptInstanceFilter = scripts.instance;
    saved.scriptCallbackFilter = scripts.callback;
    saved.scriptSceneFilter = scripts.scene;
    saved.performanceRecording = profiler::Profiler::IsEnabled();
    saved.scriptRecording = scene::ScriptProfiler::IsRecording();
}

void ProfilerPanel::OnRenderContent(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    profilerview::SyncDrawnProfilerViews(st, *ctx.profilerHistory);
    profilerview::DrawProfilerToolbar(ctx);
    profilerview::DrawProfilerFrameStrip(ctx);
    profilerview::DrawProfilerVerdict(ctx);
    ImGui::Spacing();
    if (!ImGui::BeginTabBar("ProfilerTabs")) {
        return;
    }

    const auto requested = st.requestedTab;
    st.requestedTab.reset();
    for (const auto& entry : TABS) {
        const ImGuiTabItemFlags flags = requested == entry.tab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
        if (!ImGui::BeginTabItem(LOC(entry.label), nullptr, flags)) {
            continue;
        }
        // メモリの一覧は CPU の計測が無くても見られる。他のタブは、選んだフレームが無ければ案内を出す。
        if (st.performance.selected || entry.tab == ProfilerTab::MEMORY) {
            entry.draw(ctx);
        } else {
            DrawNoCapture(ctx);
        }
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
}

} // namespace fbzz::editor
