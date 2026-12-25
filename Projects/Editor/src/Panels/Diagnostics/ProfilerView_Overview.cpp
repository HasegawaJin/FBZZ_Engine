/// @file    ProfilerView_Overview.cpp
/// @brief   Profiler の全タブに共通する上段 (操作列・フレームの帯・判定) の描画。
/// @author  Hasegawa Jin
/// @date    2026-10-03

#include "ProfilerViewInternal.hpp"

#include <UI/PanelToolbar.hpp>
#include <Editor/Diagnostics/Performance/FrameTimeGraph.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Profiler/ScriptProfiler.hpp>

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr size_t STRIP_CAPACITY = 240; ///< 帯に並べるフレーム数。履歴が持てる最大のフレーム数と同じ。
constexpr float HEAVY_SNAP_PIXELS = 4.0f; ///< 帯で重いフレームへ吸い寄せる距離 [px]。棒は数 px しかなく、狙って押しにくい。
constexpr size_t MAX_HEAVY_FRAMES = 10; ///< 重いフレームの一覧に並べる件数。
constexpr double MIN_STRIP_BUDGET_RATIO = 1.5; ///< 帯の縦軸に最低限入れる、目標フレーム時間の倍率。
constexpr double MAX_STRIP_BUDGET_RATIO = 4.0; ///< 帯の縦軸の上限にする、目標フレーム時間の倍率。

/// @brief 帯に並べる 1 フレームぶんの値。
struct StripFrame {
    std::shared_ptr<const PerformanceCapture> frame; ///< 対象のフレーム。
    float durationMs = 0.0f; ///< 所要時間 [ms]。
};

/// @brief 判定の見出し・色・説明をまとめたもの。
struct Verdict {
    const char* title = ""; ///< 見出し。訳した文字列。
    ThemeColor color = ThemeColor::Success; ///< 見出しの色。
    std::string reason; ///< 原因の説明。
};

/// @brief CPU と GPU の帯に使う、選んだフレームの時間。
struct FrameNumbers {
    detail::MainThreadBreakdown cpu; ///< メインスレッドの内訳。
    detail::MainThreadBreakdown usual; ///< 比べる相手の内訳。
    detail::GpuDisplaySummary gpu; ///< GPU 時間の集計。
    detail::FrameGpu gpuSource; ///< GPU 計測の出どころ。
    detail::ProfilerFrameTimes times; ///< 判定に使う時間。
};

/// @brief 1 つの操作に真偽値の引数を付けて実行する。
void InvokeRecording(EditorContext& ctx, const char* operatorId, bool recording)
{
    OpArgs args;
    args.Set("recording", recording);
    RunOperator(ctx, operatorId, args);
}

/// @brief 前後のフレームへ移るボタンと、固定・追従の切り替えを出す。
void DrawFrameNavigation(ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const bool frozen = st.performance.frozen;
    ImGui::BeginDisabled(st.performance.frames.empty());

    // 押し続けると送り続ける。固定していないときに押すと、その場で固定してから移る。
    ImGui::PushItemFlag(ImGuiItemFlags_ButtonRepeat, true);
    if (ImGui::ArrowButton("##previousFrame", ImGuiDir_Left)) {
        StepProfilerFrame(st, store, -1);
    }
    ImGui::SetItemTooltip("%s", LOCT("Previous frame (Left arrow while pointing at the frame bars)"));
    ImGui::SameLine(0.0f, 1.0f);
    if (ImGui::ArrowButton("##nextFrame", ImGuiDir_Right)) {
        StepProfilerFrame(st, store, 1);
    }
    ImGui::SetItemTooltip("%s", LOCT("Next frame (Right arrow while pointing at the frame bars)"));
    ImGui::PopItemFlag();

    // 表示が切り替わっても後ろの項目が動かないよう、長い方の幅で固定する。
    ImGui::SameLine();
    const char* pause = LOC("Pause here");
    const char* follow = LOC("Back to latest");
    const float width = (std::max)(toolbar::ButtonWidth(pause), toolbar::ButtonWidth(follow));
    if (frozen) {
        ImGui::PushStyleColor(ImGuiCol_Button, EditorTheme::Color(ThemeColor::AccentActive));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorTheme::Color(ThemeColor::Accent));
        if (ImGui::Button(follow, {width, 0.0f})) {
            FollowLatestFrame(st, store);
        }
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("%s", LOCT("Stops looking at this frame and follows the latest one again."));
    } else {
        if (ImGui::Button(pause, {width, 0.0f})) {
            SelectProfilerFrame(st, store, st.performance.selected);
        }
        ImGui::SetItemTooltip("%s", LOCT("Keeps the current frame on screen. Recording continues in the background."));
    }
    ImGui::EndDisabled();

    if (st.performance.selected) {
        char label[64];
        std::snprintf(label, sizeof(label), LOCT("Frame %llu"), static_cast<unsigned long long>(st.performance.selected->applicationFrameSerial));
        toolbar::SameLineIfFits(ImGui::CalcTextSize(label).x);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", label);
    }
}

/// @brief しきい値を超えたフレームを重い順に並べ、選ぶとそのフレームへ移る一覧を出す。
void DrawHeavyFrameList(EditorContext& ctx, ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const auto durations = ViewFrameDurations(st);
    const double thresholdMs = SpikeThresholdMs(ctx, st.display);
    const auto heavy = detail::FindHeavyFrames(durations, thresholdMs, MAX_HEAVY_FRAMES);
    std::vector<StripFrame> entries;
    for (const size_t index : heavy) {
        entries.push_back({st.performance.frames[index], durations[index]});
    }

    // 最も重かったフレームは、履歴から流れた後もここから戻れるようにする。
    const auto& worst = st.performance.spike;
    const bool listed = std::any_of(entries.begin(), entries.end(), [&](const StripFrame& entry) { return entry.frame == worst; });
    if (worst && !listed) {
        entries.insert(entries.begin(), {worst, static_cast<float>(st.display.worstFrameMs)});
    }

    char preview[64];
    if (entries.empty()) {
        std::snprintf(preview, sizeof(preview), "%s", LOCT("No heavy frames"));
    } else {
        std::snprintf(preview, sizeof(preview), LOCT("Heavy frames: %zu"), entries.size());
    }
    const float width = ImGui::GetFontSize() * 11.0f;
    toolbar::SameLineIfFits(width);
    ImGui::SetNextItemWidth(width);
    ImGui::BeginDisabled(entries.empty());
    const bool open = ImGui::BeginCombo("##heavyFrames", preview, ImGuiComboFlags_HeightLarge);
    if (open) {
        for (const StripFrame& entry : entries) {
            char label[96];
            std::snprintf(label, sizeof(label), LOCT("%.1f ms   frame %llu"), static_cast<double>(entry.durationMs),
                static_cast<unsigned long long>(entry.frame->applicationFrameSerial));
            ImGui::PushID(static_cast<int>(entry.frame->applicationFrameSerial));
            if (ImGui::Selectable(label, entry.frame == st.performance.selected)) {
                SelectProfilerFrame(st, store, entry.frame);
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (!open && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip(LOCT("Frames that took %.1f ms or longer. Choose one to open it."), thresholdMs);
    }
}

/// @brief CPU の収集範囲を絞る入力欄を出す。
void DrawCollectionRange(EditorContext& ctx, CollectionFormState& form)
{
    const auto requested = profiler::Profiler::GetRequestedCaptureFilter();
    if (requested != form.observed) {
        std::snprintf(form.category, sizeof(form.category), "%s", requested.category.c_str());
        std::snprintf(form.scope, sizeof(form.scope), "%s", requested.scope.c_str());
        form.observed = requested;
    }
    ImGui::BeginDisabled(ctx.profilerHistory->Benchmark().IsActive());
    ImGui::InputTextWithHint(LOC("Category to collect"), LOCT("Exact name; empty = all"), form.category, sizeof(form.category));
    ImGui::InputTextWithHint(LOC("Scope to collect"), LOCT("Part of the name; empty = all"), form.scope, sizeof(form.scope));
    if (ImGui::Button(LOC("Apply range"))) {
        OpArgs args;
        args.Set("category", std::string(form.category));
        args.Set("scope", std::string(form.scope));
        RunOperator(ctx, "profiler.performance.set_capture_filter", args);
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Collect all"))) {
        RunOperator(ctx, "profiler.performance.set_capture_filter");
        form = {};
    }
    ImGui::EndDisabled();
}

/// @brief 選んだフレームの出自と標本数を、調査用にまとめて出す。
void DrawTechnicalDetails(const PerformanceCapture& frame, const ProfilerViewState& st)
{
    ImGui::Text(LOCT("Session %llu / application frame %llu / internal frame %llu"), static_cast<unsigned long long>(frame.captureSessionId),
        static_cast<unsigned long long>(frame.applicationFrameSerial), static_cast<unsigned long long>(frame.frameIndex));
    ImGui::Text(LOCT("Samples %u / %u, filtered %u, dropped %u"), frame.recordedSampleCount, frame.sampleCapacity,
        frame.filteredSampleCount, frame.droppedSampleCount);
    ImGui::Text(LOCT("Dropped: capacity %u, depth %u, descriptors %u; faulted %u, aborted %u"), frame.capacityDroppedSampleCount,
        frame.depthDroppedSampleCount, frame.descriptorDroppedSampleCount, frame.faultedSampleCount, frame.abortedSampleCount);
    ImGui::Text(LOCT("Main thread %.3f ms, sum of root scopes %.3f ms"), frame.cpuFrameElapsedMs, frame.scopeRootSumMs);
    ImGui::Text(LOCT("Frames kept %zu, evicted %llu"), st.performance.frames.size(), static_cast<unsigned long long>(st.performance.historyEvictedFrameCount));
    if (st.profTree.unavailableReason != nullptr) {
        ImGui::TextUnformatted(st.profTree.unavailableReason);
    }
}

void DrawSettingsPopup(EditorContext& ctx, ProfilerViewState& st, ProfilerHistoryStore& store)
{
    const float font = ImGui::GetFontSize();
    ImGui::PushItemWidth(font * 11.0f);

    ImGui::SeparatorText(LOC("Also record"));
    bool scripts = scene::ScriptProfiler::IsRecording();
    if (ImGui::Checkbox(LOC("C# scripts, per call"), &scripts)) {
        InvokeRecording(ctx, "profiler.script.set_recording", scripts);
    }
    ImGui::SetItemTooltip("%s", LOCT("Measures every script callback. It adds a little cost while it is on."));
    bool memory = store.IsMemoryRecording();
    if (ImGui::Checkbox(LOC("Memory history"), &memory)) {
        store.SetMemoryRecording(memory);
    }

    ImGui::SeparatorText(LOC("Heavy frames"));
    ImGui::Checkbox(LOC("Keep the heaviest frame"), &st.display.catchSpikes);
    ImGui::SetItemTooltip("%s", LOCT("Keeps the slowest frame available even after it scrolls out of the history."));
    ImGui::Checkbox(LOC("Set the limit from the target fps"), &st.display.automaticSpikeThreshold);
    ImGui::BeginDisabled(st.display.automaticSpikeThreshold);
    float thresholdMs = static_cast<float>(SpikeThresholdMs(ctx, st.display));
    if (ImGui::DragFloat(LOC("Heavy from"), &thresholdMs, 0.5f, 1.0f, 1000.0f, "%.1f ms", ImGuiSliderFlags_AlwaysClamp)) {
        st.display.spikeThresholdMs = thresholdMs;
    }
    ImGui::EndDisabled();

    ImGui::SeparatorText(LOC("Usual time"));
    ImGui::SliderInt(LOC("Frames to compare"), &st.display.historyFrameLimit, 10, 240, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("%s", LOCT("\"Usual\" is the middle value over this many recent frames."));

    if (ImGui::CollapsingHeader(LOC("CPU collection range"))) {
        DrawCollectionRange(ctx, st.collection);
        ImGui::TextDisabled("%s", LOCT("Narrows what is measured, not just what is shown."));
    }
    if (st.performance.selected && ImGui::CollapsingHeader(LOC("Technical details"))) {
        DrawTechnicalDetails(*st.performance.selected, st);
    }

    ImGui::Separator();
    ImGui::BeginDisabled(store.Benchmark().IsActive());
    if (ImGui::Button(LOC("Clear history"))) {
        ClearProfilerViews(st, store);
    }
    ImGui::EndDisabled();
    ImGui::PopItemWidth();
}

/// @brief 終わった比較計測の結果と、基準との差を出す。
void DrawBenchmarkResult(EditorContext& ctx, const PerformanceBenchmarkCapture& capture)
{
    const auto& status = capture.Status();
    const auto report = capture.Report();
    ImGui::SeparatorText(LOC("Measured result"));
    ImGui::Text(LOCT("%s: middle %.2f ms, slowest 5%% from %.2f ms (%llu frames)"), report.label.c_str(), report.cpu.p50Ms,
        report.cpu.p95Ms, static_cast<unsigned long long>(status.capturedFrames));

    const auto* reference = ctx.profilerHistory->BenchmarkReference();
    const auto comparison = ComparePerformanceBenchmarks(reference ? *reference : report, report);
    if (reference && comparison.comparable) {
        const ThemeColor color = comparison.cpuP50DeltaMs > 0.0 ? ThemeColor::Warning : ThemeColor::Success;
        ImGui::TextColored(EditorTheme::Color(color), LOCT("Against %s: middle %+.2f ms, slowest 5%% %+.2f ms"),
            reference->label.c_str(), comparison.cpuP50DeltaMs, comparison.cpuP95DeltaMs);
    }
    for (const auto& warning : comparison.warnings) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Warning));
        widgets::TextWrapped("%s", warning.c_str());
        ImGui::PopStyleColor();
    }

    if (ImGui::Button(LOC("Use as the reference"))) {
        RunOperator(ctx, "profiler.benchmark.set_reference");
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Copy as JSON"))) {
        OpArgs args;
        args.Set("count", 1);
        const auto result = InvokeOperator(ctx, "profiler.benchmark.result", args);
        std::string json;
        if (result.ok && WriteOpDataJson(result.data, json)) {
            ImGui::SetClipboardText(json.c_str());
        }
    }
}

/// @brief 同じ条件で計測を繰り返し、変更の前後を比べるフォームを出す。
void DrawBenchmarkPopup(EditorContext& ctx, BenchmarkFormState& form)
{
    const auto& capture = ctx.profilerHistory->Benchmark();
    const auto& status = capture.Status();
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetFontSize() * 30.0f);
    ImGui::TextDisabled("%s", LOCT("Measures the same scene before and after a change and compares the two. Keep the camera and settings the same."));
    ImGui::PopTextWrapPos();

    ImGui::PushItemWidth(ImGui::GetFontSize() * 20.0f);
    ImGui::BeginDisabled(capture.IsActive());
    ImGui::InputText(LOC("Run label"), form.label, sizeof(form.label));
    ImGui::InputTextWithHint(LOC("What was measured"), LOCT("Scene and what happens in it"), form.scenario, sizeof(form.scenario));
    ImGui::InputTextWithHint(LOC("Camera used"), LOCT("Fixed camera or repeatable path"), form.camera, sizeof(form.camera));
    ImGui::InputTextWithHint(LOC("Fixed settings"), LOCT("dt, seed, quality, build"), form.configuration, sizeof(form.configuration));
    ImGui::InputInt(LOC("Frames to skip first"), &form.warmupFrames);
    ImGui::InputInt(LOC("Frames to measure"), &form.sampleFrames);
    form.warmupFrames = std::clamp(form.warmupFrames, 0, 60000);
    form.sampleFrames = std::clamp(form.sampleFrames, 1, 60000);
    ImGui::BeginDisabled(form.label[0] == '\0');
    if (ImGui::Button(LOC("Start measuring"))) {
        OpArgs args;
        args.Set("label", std::string(form.label));
        args.Set("warmupFrames", form.warmupFrames);
        args.Set("sampleFrames", form.sampleFrames);
        args.Set("scenario", std::string(form.scenario));
        args.Set("camera", std::string(form.camera));
        args.Set("configuration", std::string(form.configuration));
        RunOperator(ctx, "profiler.benchmark.start", args);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::PopItemWidth();

    if (capture.IsActive()) {
        const size_t total = status.warmupFrames + status.sampleFrames;
        const size_t done = status.warmedFrames + status.capturedFrames;
        ImGui::ProgressBar(total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f);
        if (ImGui::Button(LOC("Cancel"))) {
            RunOperator(ctx, "profiler.benchmark.cancel");
        }
    }
    if (status.state == PerformanceBenchmarkState::FAILED || status.state == PerformanceBenchmarkState::CANCELLED) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("The measurement was interrupted. Start it again."));
    }
    if (status.state == PerformanceBenchmarkState::COMPLETE) {
        DrawBenchmarkResult(ctx, capture);
    }
}

/// @brief 帯の 1 本の色。目標に収まっているかで決める。
ImU32 StripColor(float durationMs, float budgetMs, bool emphasized)
{
    ImVec4 color = widgets::FrameBudgetColor(durationMs, budgetMs);
    color.w = emphasized ? 1.0f : 0.6f;
    return ImGui::GetColorU32(color);
}

/// @brief 帯の背景に、目標フレーム時間の線と目盛りを描く。
void DrawStripScale(const ImRect& area, double topMs, double budgetMs)
{
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const float y = area.Max.y - area.GetHeight() * static_cast<float>(budgetMs / topMs);
    drawList->AddLine({area.Min.x, y}, {area.Max.x, y}, EditorTheme::ColorU32(ThemeColor::Text, 0.55f));
    char label[64];
    std::snprintf(label, sizeof(label), LOCT("target %.1f ms (%.0f fps)"), budgetMs, 1000.0 / budgetMs);
    const ImVec2 size = ImGui::CalcTextSize(label);
    const ImVec2 position{area.Min.x + 4.0f, y - size.y - 1.0f};
    drawList->AddRectFilled({position.x - 2.0f, position.y}, {position.x + size.x + 2.0f, position.y + size.y}, EditorTheme::ColorU32(ThemeColor::Canvas, 0.75f), 2.0f);
    drawList->AddText(position, EditorTheme::ColorU32(ThemeColor::TextMuted), label);
}

FrameNumbers CollectFrameNumbers(EditorContext& ctx, const PerformanceCapture& frame)
{
    ProfilerViewState& st = *ctx.profilerView;
    FrameNumbers numbers;
    numbers.cpu = detail::BreakDownMainThread(st.profTree, frame.cpuFrameElapsedMs);
    numbers.usual = st.reference.serial != 0 ? st.reference.breakdown : detail::MedianBreakdown(st.profHistory.breakdowns);
    numbers.gpuSource = detail::ResolveFrameGpu(st.performance);
    if (numbers.gpuSource.snapshot) {
        numbers.gpu = detail::SummarizeGpuDisplay(*numbers.gpuSource.snapshot, frame.applicationFrameSerial);
    }

    // 所要時間は次のフレームが持つ。残してある重いフレームは、捕まえたときの値を使う。
    auto& times = numbers.times;
    times.budgetMs = FrameBudgetMs(ctx);
    times.cpuElapsedMs = frame.cpuFrameElapsedMs;
    times.cpuWaitMs = numbers.cpu.Of(ProfilerCategoryId::WAITING);
    const auto& frames = st.performance.frames;
    const auto current = std::find(frames.begin(), frames.end(), st.performance.selected);
    if (st.performance.selected == st.performance.spike) {
        times.intervalMs = st.display.worstFrameMs;
    } else if (current != frames.end() && std::next(current) != frames.end()) {
        times.intervalMs = detail::FrameDurationMs(frame, **std::next(current));
    }

    // 合計が無くても、パスだけで目標を超えていれば GPU が原因と言える。超えていなければ何も言えない。
    const bool passesAloneOver = numbers.gpu.passSumAvailable && numbers.gpu.passSumMs > times.budgetMs * detail::FRAME_BUDGET_TOLERANCE;
    if (numbers.gpu.totalAvailable) {
        times.gpuMs = numbers.gpu.totalMs;
    } else if (passesAloneOver) {
        times.gpuMs = numbers.gpu.passSumMs;
    }
    return numbers;
}

/// @brief 普段より増えた分類、または最も重い分類を 1 文にする。
std::string DescribeCpuChange(const FrameNumbers& numbers)
{
    const auto change = detail::FindLargestChange(numbers.cpu, numbers.usual, numbers.times.budgetMs);
    if (!change) {
        return {};
    }
    const char* name = LOCT(detail::ProfilerCategoryInfo(change->id).name);
    char text[192];
    if (change->increased && change->baselineMs >= COMPARABLE_MS) {
        std::snprintf(text, sizeof(text), LOCT("%s takes %.1fx its usual time (%.1f -> %.1f ms)."), name,
            change->currentMs / change->baselineMs, change->baselineMs, change->currentMs);
    } else if (change->increased) {
        std::snprintf(text, sizeof(text), LOCT("%s takes %.1f ms; it usually takes almost none."), name, change->currentMs);
    } else {
        std::snprintf(text, sizeof(text), LOCT("The heaviest part is %s, %.1f ms."), name, change->currentMs);
    }
    return text;
}

/// @brief 最も重い GPU パスを 1 文にする。
std::string DescribeHeaviestPass(const FrameNumbers& numbers)
{
    if (!numbers.gpuSource.snapshot) {
        return {};
    }
    const auto groups = detail::BuildGpuPassGroups(*numbers.gpuSource.snapshot);
    const auto heaviest = std::max_element(groups.begin(), groups.end(), [](const auto& a, const auto& b) { return a.gpuMs < b.gpuMs; });
    if (heaviest == groups.end() || !heaviest->available) {
        return {};
    }
    char text[192];
    std::snprintf(text, sizeof(text), LOCT("The heaviest pass is %s, %.1f ms."), heaviest->source->name.c_str(), heaviest->gpuMs);
    return text;
}

Verdict JudgeFrameNumbers(const FrameNumbers& numbers)
{
    switch (detail::JudgeFrame(numbers.times)) {
    case detail::FrameBottleneck::WITHIN_BUDGET:
        return {LOCT("Within the target"), ThemeColor::Success, DescribeCpuChange(numbers)};
    case detail::FrameBottleneck::CPU:
        return {LOCT("The CPU is the cause"), ThemeColor::Danger, DescribeCpuChange(numbers)};
    case detail::FrameBottleneck::GPU:
        return {LOCT("The GPU is the cause"), ThemeColor::Danger, DescribeHeaviestPass(numbers)};
    case detail::FrameBottleneck::CPU_AND_GPU:
        return {LOCT("Both CPU and GPU are the cause"), ThemeColor::Danger, DescribeCpuChange(numbers) + " " + DescribeHeaviestPass(numbers)};
    case detail::FrameBottleneck::WAITING:
        return {LOCT("Stretched by waiting"), ThemeColor::Warning,
            LOCT("CPU and GPU both fit the target. Something else held the frame, such as VSync, the frame limit or the window.")};
    case detail::FrameBottleneck::UNKNOWN:
        break;
    }
    return {LOCT("The CPU is not the cause"), ThemeColor::Warning, LOCT("The GPU time was not measured, so the cause is not confirmed.")};
}

/// @brief 1 本の横棒の左に、名前と時間を出す。
/// @return 棒を描く範囲。
ImRect DrawBarLabel(const char* name, const char* value, float labelWidth)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetTextLineHeight();
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddText(origin, EditorTheme::ColorU32(ThemeColor::TextMuted), name);
    const float valueWidth = ImGui::CalcTextSize(value).x;
    drawList->AddText({origin.x + labelWidth - valueWidth - ImGui::GetFontSize() * 0.6f, origin.y}, EditorTheme::ColorU32(ThemeColor::Text), value);
    const ImRect bar({origin.x + labelWidth, origin.y}, {origin.x + ImGui::GetContentRegionAvail().x, origin.y + height});
    drawList->AddRectFilled(bar.Min, bar.Max, EditorTheme::ColorU32(ThemeColor::Field), 3.0f);
    return bar;
}

/// @brief メインスレッドの内訳を積み上げの横棒で出す。クリックで CPU タブを絞り込む。
void DrawCpuBar(ProfilerViewState& st, const FrameNumbers& numbers, double scaleMs, float labelWidth)
{
    char value[32];
    std::snprintf(value, sizeof(value), "%.1f ms", numbers.times.cpuElapsedMs);
    const ImRect bar = DrawBarLabel("CPU", value, labelWidth);
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(bar.Min);
    ImGui::InvisibleButton("##cpuBar", bar.GetSize());
    const bool hovered = ImGui::IsItemHovered();
    const float mouseX = ImGui::GetIO().MousePos.x;

    float x = bar.Min.x;
    const auto segment = [&](const char* name, double ms, ImU32 color, std::optional<ProfilerCategoryId> id) {
        const float width = (std::min)(bar.GetWidth() * static_cast<float>(ms / scaleMs), bar.Max.x - x);
        if (width <= 0.0f) {
            return;
        }
        drawList->AddRectFilled({x, bar.Min.y}, {x + width, bar.Max.y}, color);
        if (hovered && mouseX >= x && mouseX < x + width) {
            ImGui::SetTooltip(LOCT("%s  %.2f ms"), name, ms);
            if (ImGui::IsItemClicked() && id) {
                st.filter.SelectCategory(st.filter.category == id ? std::nullopt : id);
                RequestProfilerTab(st, ProfilerTab::CPU);
            }
        }
        x += width;
    };
    for (const auto& category : detail::ProfilerCategories()) {
        segment(LOCT(category.name), numbers.cpu.Of(category.id), category.color, category.id);
    }
    segment(LOCT("Not measured"), numbers.cpu.unattributedMs, EditorTheme::ColorU32(ThemeColor::BorderStrong, 0.7f), std::nullopt);
}

/// @brief 測れた描画パスの GPU 時間を、影・照明といった区分ごとに合計したもの。
struct PassStageTimes {
    std::array<double, detail::PROFILER_GROUP_COUNT> groupMs{}; ///< 区分ごとの GPU 時間 [ms]。
    double otherMs = 0.0; ///< 区分の無いパスの GPU 時間 [ms]。
};

PassStageTimes SumPassStages(const detail::FrameGpu& source)
{
    PassStageTimes result;
    if (!source.snapshot) {
        return result;
    }
    for (const auto& pass : source.snapshot->passes) {
        if (!detail::IsGpuPassMeasured(*source.snapshot, pass)) {
            continue;
        }
        const auto group = detail::ClassifyRenderPass(pass.name);
        (group ? result.groupMs[static_cast<size_t>(*group)] : result.otherMs) += pass.gpuMs;
    }
    return result;
}

/// @brief GPU の時間を、区分ごとに色分けした横棒で出す。クリックで GPU タブを開く。
void DrawGpuBar(ProfilerViewState& st, const FrameNumbers& numbers, double scaleMs, float labelWidth)
{
    const auto& gpu = numbers.gpu;
    const bool measured = gpu.totalAvailable || gpu.passSumAvailable;
    const double gpuMs = gpu.totalAvailable ? gpu.totalMs : gpu.passSumMs;
    char value[32] = "-";
    if (measured) {
        std::snprintf(value, sizeof(value), "%.1f ms", gpuMs);
    }
    const ImRect bar = DrawBarLabel("GPU", value, labelWidth);
    ImGui::SetCursorScreenPos(bar.Min);
    if (ImGui::InvisibleButton("##gpuBar", bar.GetSize())) {
        RequestProfilerTab(st, ProfilerTab::GPU);
    }
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    if (!measured) {
        drawList->AddText({bar.Min.x + 6.0f, bar.Min.y}, EditorTheme::ColorU32(ThemeColor::TextFaint), LOCT("The GPU time was not measured."));
        return;
    }

    // パスで説明できる分を区分の色で、合計との差 (ImGui・転送など) を薄い色で塗る。
    const bool hovered = ImGui::IsItemHovered();
    const float mouseX = ImGui::GetIO().MousePos.x;
    const auto position = [&](double ms) { return bar.Min.x + bar.GetWidth() * static_cast<float>(std::clamp(ms / scaleMs, 0.0, 1.0)); };
    drawList->AddRectFilled(bar.Min, {position(gpuMs), bar.Max.y}, EditorTheme::ColorU32(ThemeColor::Secondary, 0.45f));
    double endMs = 0.0;
    const char* hoveredName = nullptr;
    double hoveredMs = 0.0;
    const auto segment = [&](const char* name, double ms, ImU32 color) {
        const float left = position((std::min)(endMs, gpuMs));
        endMs += ms;
        const float right = position((std::min)(endMs, gpuMs));
        drawList->AddRectFilled({left, bar.Min.y}, {right, bar.Max.y}, color);
        if (hovered && mouseX >= left && mouseX < right) {
            hoveredName = name;
            hoveredMs = ms;
        }
    };
    const PassStageTimes stages = SumPassStages(numbers.gpuSource);
    for (const auto& group : detail::ProfilerGroups()) {
        segment(LOCT(group.name), stages.groupMs[static_cast<size_t>(group.id)], group.color);
    }
    segment(LOCT("Other passes"), stages.otherMs, EditorTheme::ColorU32(ThemeColor::Secondary, 0.9f));
    if (!hovered) {
        return;
    }
    ImGui::BeginTooltip();
    if (hoveredName != nullptr) {
        ImGui::Text(LOCT("%s  %.2f ms"), hoveredName, hoveredMs);
    }
    if (gpu.totalAvailable) {
        ImGui::Text(LOCT("Whole frame %.2f ms, render passes %.2f ms"), gpu.totalMs, gpu.passSumMs);
    } else {
        ImGui::Text(LOCT("Render passes only %.2f ms"), gpu.passSumMs);
    }
    if (numbers.gpuSource.age > 0) {
        ImGui::TextDisabled(LOCT("Measured %llu frames earlier; the result for this frame has not arrived."), static_cast<unsigned long long>(numbers.gpuSource.age));
    }
    ImGui::EndTooltip();
}

/// @brief 計測が欠けているときの注意を 1 行で出す。
void DrawCaptureWarning(const ProfilerViewState& st, const PerformanceCapture& frame)
{
    std::vector<std::string> notes;
    char text[192];
    if (!frame.complete || frame.droppedSampleCount != 0) {
        std::snprintf(text, sizeof(text), LOCT("%u measurements were lost in this frame; the totals are partial."), frame.droppedSampleCount);
        notes.emplace_back(text);
    }
    if (!frame.captureFilter.category.empty() || !frame.captureFilter.scope.empty()) {
        notes.emplace_back(LOCT("Only part of the CPU is being collected. Change the range in Settings."));
    }
    if (st.profTree.unavailableReason != nullptr) {
        notes.emplace_back(LOCT("Part of the call tree could not be built; some rows are missing."));
    }
    if (st.cpuRows.Limited()) {
        notes.emplace_back(LOCT("There are too many rows; some are not shown."));
    }
    if (st.performance.budgetBlocked) {
        notes.emplace_back(LOCT("The history is full, so new frames are not added."));
    }
    if (notes.empty()) {
        return;
    }

    ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s  %s", icons::Or(icons::kWarning, "!"), notes.front().c_str());
    if (notes.size() > 1 && ImGui::IsItemHovered()) {
        ImGui::BeginTooltip();
        for (const auto& note : notes) {
            ImGui::TextUnformatted(note.c_str());
        }
        ImGui::EndTooltip();
    }
}

} // namespace

void DrawProfilerToolbar(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    ProfilerHistoryStore& store = *ctx.profilerHistory;

    bool recording = profiler::Profiler::IsEnabled();
    if (ImGui::Checkbox(LOC("Record frames"), &recording)) {
        InvokeRecording(ctx, "profiler.performance.set_recording", recording);
    }
    ImGui::SetItemTooltip("%s", LOCT("Measures every frame. Turn it off to keep the current history as it is."));
    ImGui::SameLine();
    DrawFrameNavigation(st, store);
    DrawHeavyFrameList(ctx, st, store);

    // 頻繁に使わない操作は右端へ寄せ、収まらなければ次の行へ送る。
    const char* compare = LOC("Compare runs...");
    const char* settings = LOC("Settings");
    const float width = toolbar::ButtonWidth(compare) + toolbar::ButtonWidth(settings, icons::kSettings) + ImGui::GetStyle().ItemSpacing.x;
    toolbar::SameLineIfFits(width);
    const float shift = ImGui::GetContentRegionAvail().x - width;
    if (shift > 0.0f) {
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + shift);
    }
    if (ImGui::Button(compare)) {
        ImGui::OpenPopup("##compareRuns");
    }
    ImGui::SameLine();
    if (toolbar::IconButton(settings, icons::kSettings)) {
        ImGui::OpenPopup("##profilerSettings");
    }
    if (ImGui::BeginPopup("##compareRuns")) {
        DrawBenchmarkPopup(ctx, st.benchmark);
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##profilerSettings")) {
        DrawSettingsPopup(ctx, st, store);
        ImGui::EndPopup();
    }
}

void DrawProfilerFrameStrip(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto& frames = st.performance.frames;
    const float height = ImGui::GetFontSize() * 4.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 1.0f);
    ImGui::InvisibleButton("##frameStrip", {width, height});
    const bool hovered = ImGui::IsItemHovered();
    const bool dragging = ImGui::IsItemActive();
    const ImRect area(origin, {origin.x + width, origin.y + height});
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    drawList->AddRectFilled(area.Min, area.Max, EditorTheme::ColorU32(ThemeColor::Canvas), 4.0f);
    if (frames.empty()) {
        return;
    }

    // 縦軸は目標の 4 倍までにする。読み込みで 1 フレームだけ数百 ms になっても、他の棒が潰れないようにするため。
    const auto durations = ViewFrameDurations(st);
    const double budgetMs = FrameBudgetMs(ctx);
    const double slowestMs = static_cast<double>(*std::max_element(durations.begin(), durations.end()));
    const double topMs = std::clamp(slowestMs * 1.05, budgetMs * MIN_STRIP_BUDGET_RATIO, budgetMs * MAX_STRIP_BUDGET_RATIO);
    const float barWidth = width / static_cast<float>(STRIP_CAPACITY);
    const size_t shown = (std::min)(frames.size(), STRIP_CAPACITY);
    const size_t first = frames.size() - shown;
    const float left = area.Max.x - barWidth * static_cast<float>(shown);
    const auto indexAt = [&](float x) {
        const float position = std::clamp((x - left) / barWidth, 0.0f, static_cast<float>(shown - 1));
        return first + static_cast<size_t>(position);
    };
    const auto nearbyHeavyFrame = [&](float x) {
        const size_t exact = indexAt(x);
        size_t best = exact;
        for (size_t index = indexAt(x - HEAVY_SNAP_PIXELS); index <= indexAt(x + HEAVY_SNAP_PIXELS); ++index) {
            best = durations[index] > durations[best] ? index : best;
        }
        return static_cast<double>(durations[best]) >= SpikeThresholdMs(ctx, st.display) ? best : exact;
    };

    // 右端が最新。選んだフレームは地色を明るくして、棒が低くても見つけられるようにする。
    for (size_t offset = 0; offset < shown; ++offset) {
        const size_t index = first + offset;
        const float x = left + barWidth * static_cast<float>(offset);
        const bool selected = frames[index] == st.performance.selected && st.performance.frozen;
        if (selected) {
            drawList->AddRectFilled({x - 1.0f, area.Min.y}, {x + barWidth + 1.0f, area.Max.y}, EditorTheme::ColorU32(ThemeColor::Text, 0.28f));
        }
        const float barHeight = height * static_cast<float>(std::clamp(static_cast<double>(durations[index]) / topMs, 0.02, 1.0));
        const float gap = barWidth >= 3.0f ? 1.0f : 0.0f;
        drawList->AddRectFilled({x, area.Max.y - barHeight}, {x + barWidth - gap, area.Max.y}, StripColor(durations[index], static_cast<float>(budgetMs), selected));
    }
    DrawStripScale(area, topMs, budgetMs);

    // 固定していない間は棒が流れ続ける。指している間だけ止めて、狙った棒を押せるようにする。
    const float mouseX = ImGui::GetIO().MousePos.x;
    st.holdLiveFrames = hovered || dragging;
    if (ImGui::IsItemActivated()) {
        SelectProfilerFrame(st, *ctx.profilerHistory, frames[nearbyHeavyFrame(mouseX)]);
        return;
    }
    if (dragging && ImGui::GetIO().MouseDelta.x != 0.0f) {
        SelectProfilerFrame(st, *ctx.profilerHistory, frames[indexAt(mouseX)]);
        return;
    }
    if (!hovered) {
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
        StepProfilerFrame(st, *ctx.profilerHistory, -1);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
        StepProfilerFrame(st, *ctx.profilerHistory, 1);
        return;
    }
    const size_t index = nearbyHeavyFrame(mouseX);
    ImGui::SetTooltip(LOCT("%.1f ms (%.0f fps)   frame %llu\nClick to open this frame."), static_cast<double>(durations[index]),
        1000.0 / (std::max)(static_cast<double>(durations[index]), 0.001), static_cast<unsigned long long>(frames[index]->applicationFrameSerial));
}

void DrawProfilerVerdict(EditorContext& ctx)
{
    ProfilerViewState& st = *ctx.profilerView;
    const auto& frame = st.performance.selected;
    if (!frame) {
        return;
    }
    const FrameNumbers numbers = CollectFrameNumbers(ctx, *frame);
    const Verdict verdict = JudgeFrameNumbers(numbers);
    const double frameMs = numbers.times.FrameMs();
    const float budgetMs = static_cast<float>(numbers.times.budgetMs);

    // 1 行目: 所要時間と判定。続けて、何が原因かを 1 文で出す。
    const float heroWidth = ImGui::GetFontSize() * 11.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float heroSize = ImGui::GetFontSize() * 1.7f;
    ImDrawList* drawList = ImGui::GetWindowDrawList();
    char milliseconds[32];
    std::snprintf(milliseconds, sizeof(milliseconds), "%.1f ms", frameMs);
    drawList->AddText(ImGui::GetFont(), heroSize, origin, ImGui::GetColorU32(widgets::FrameBudgetColor(static_cast<float>(frameMs), budgetMs)), milliseconds);
    const float used = ImGui::GetFont()->CalcTextSizeA(heroSize, FLT_MAX, 0.0f, milliseconds).x;
    char framesPerSecond[32];
    std::snprintf(framesPerSecond, sizeof(framesPerSecond), "%.0f fps", 1000.0 / (std::max)(frameMs, 0.001));
    drawList->AddText({origin.x + used + 6.0f, origin.y + heroSize - ImGui::GetFontSize() * 1.15f}, EditorTheme::ColorU32(ThemeColor::TextMuted), framesPerSecond);

    ImGui::SetCursorScreenPos({origin.x + heroWidth, origin.y});
    ImGui::BeginGroup();
    ImGui::TextColored(EditorTheme::Color(verdict.color), "%s", verdict.title);
    widgets::WrappedText(verdict.reason.empty() ? " " : verdict.reason.c_str());
    ImGui::EndGroup();

    // 2 行目以降: CPU と GPU を同じ縮尺で並べ、目標の線を超えたかを見せる。
    const double longestMs = (std::max)({numbers.times.cpuElapsedMs, numbers.times.gpuMs.value_or(0.0), frameMs});
    const double scaleMs = (std::max)(longestMs * 1.02, numbers.times.budgetMs * 1.25);
    const float labelWidth = ImGui::GetFontSize() * 7.0f;
    const float top = ImGui::GetCursorScreenPos().y;
    DrawCpuBar(st, numbers, scaleMs, labelWidth);
    DrawGpuBar(st, numbers, scaleMs, labelWidth);
    const float bottom = ImGui::GetItemRectMax().y;
    const float barLeft = origin.x + labelWidth;
    const float barWidth = ImGui::GetItemRectMax().x - barLeft;
    const float x = barLeft + barWidth * static_cast<float>(numbers.times.budgetMs / scaleMs);
    drawList->AddLine({x, top - 2.0f}, {x, bottom + 2.0f}, EditorTheme::ColorU32(ThemeColor::Text, 0.8f), 1.5f);

    DrawCaptureWarning(st, *frame);
}

} // namespace fbzz::editor::profilerview
