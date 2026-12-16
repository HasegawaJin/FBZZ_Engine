/// @file    AnalysisPanel_Operators.cpp
/// @brief   Profiler / Memory 表示設定を AI バスと Operator へ公開する登録関数。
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

void RegisterProfilerViewOperators(OperatorRegistry& registry)
{
    for (const bool memory : {false, true}) {
        for (const bool configure : {false, true}) {
            EditorOperator op;
            op.id = std::string(memory ? "profiler.memory.view." : "profiler.performance.view.")
                + (configure ? "configure" : "inspect");
            op.label = op.id;
            op.category = "Profiler";
            op.kind = configure ? OpKind::Action : OpKind::Query;
            op.desc = memory ? "Handles tag, filter and history chart axis settings."
                             : "Handles category, display format, history and spike detection settings.";
            if (configure && memory) {
                op.params = {
                    {"search", OpParamType::String, "Tag filter", false, {}},
                    {"tag", OpParamType::String, "Graph tag", false, {}},
                    {"autoFit", OpParamType::Bool, "Fit the graph automatically", false, {}},
                    {"xMin", OpParamType::Float, "Lower sample index", false, {}},
                    {"xMax", OpParamType::Float, "Upper sample index", false, {}},
                    {"yMin", OpParamType::Float, "Lower MB bound", false, {}},
                    {"yMax", OpParamType::Float, "Upper MB bound", false, {}}
                };
            } else if (configure) {
                op.params = {
                    {"search", OpParamType::String, "CPU scope filter", false, {}},
                    {"category", OpParamType::String, "Profiler category", false, {}},
                    {"minMs", OpParamType::Float, "Minimum scope duration", false, {}},
                    {"flat", OpParamType::Bool, "Flat view", false, {}},
                    {"historyFrames", OpParamType::Int, "History plot size", false, {}},
                    {"catchSpikes", OpParamType::Bool, "Detect frame spikes", false, {}},
                    {"spikeThresholdMs", OpParamType::Float, "Spike duration threshold", false, {}}
                };
            }
            op.exec = [memory, configure](OpContext& opContext, const OpArgs& args) {
                ProfilerViewState& st = *opContext.ctx.profilerView;
                auto* filter = memory ? st.memoryFilter.tagFilter : st.profilerFilter.nameFilter;
                const size_t capacity = memory ? sizeof(st.memoryFilter.tagFilter) : sizeof(st.profilerFilter.nameFilter);
                if (configure) {
                    const auto search = args.GetString("search");
                    if (search.size() >= capacity || search.find('\0') != std::string::npos) {
                        return OpResult::Err("BAD_ARG", "search");
                    }
                    if (memory) {
                        const auto tag = args.GetString("tag", st.memHistory.selectedTag);
                        if (args.Has("tag") && !tag.empty() && !st.memHistory.tagUsedMB.contains(tag)) {
                            return OpResult::Err("BAD_ARG", "tag");
                        }
                        const bool axis = args.Has("xMin") || args.Has("xMax") || args.Has("yMin") || args.Has("yMax");
                        const float xMin = args.GetFloat("xMin");
                        const float xMax = args.GetFloat("xMax");
                        const float yMin = args.GetFloat("yMin");
                        const float yMax = args.GetFloat("yMax");
                        // 手動の表示範囲は両軸を指定し、自動調整と同時には適用しない。
                        if (axis) {
                            const bool hasBothAxes = args.Has("xMin") && args.Has("xMax") && args.Has("yMin") && args.Has("yMax");
                            if (!hasBothAxes || args.GetBool("autoFit")) {
                                return OpResult::Err("BAD_ARG", "xMin/xMax/yMin/yMax");
                            }
                            const bool finiteLimits = std::isfinite(xMin) && std::isfinite(xMax)
                                && std::isfinite(yMin) && std::isfinite(yMax);
                            if (!finiteLimits || xMax - xMin < 1 || yMin < 0 || yMin >= yMax) {
                                return OpResult::Err("BAD_ARG", "xMin/xMax/yMin/yMax");
                            }
                        }

                        const bool autoFit = args.GetBool("autoFit", tag != st.memHistory.selectedTag || st.memHistory.autoFit);
                        st.memHistory.selectedTag = tag;
                        st.memHistory.autoFit = !axis && autoFit;
                        if (st.memHistory.autoFit) {
                            st.memHistory.applyLimits = false;
                        }
                        if (axis) {
                            st.memHistory.limits.emplace(xMin, xMax, yMin, yMax);
                            st.memHistory.applyLimits = true;
                        }
                    } else {
                        const auto category = args.GetString("category", k_profilerCategoryNames[st.profilerFilter.categoryFilterIndex]);
                        const auto categoryIt = std::find(std::begin(k_profilerCategoryNames), std::end(k_profilerCategoryNames), category);
                        const int frames = args.GetInt("historyFrames", st.profilerDisplay.historyFrameLimit);
                        const float minMs = args.GetFloat("minMs", st.profilerFilter.minMsFilter);
                        const float threshold = args.GetFloat("spikeThresholdMs", st.profilerDisplay.spikeThresholdMs);
                        if (categoryIt == std::end(k_profilerCategoryNames) || frames < 10 || frames > 240
                            || !std::isfinite(minMs) || minMs < 0 || !(threshold >= 1 && threshold <= 1000)) {
                            return OpResult::Err("BAD_ARG", "category/historyFrames/minMs/spikeThresholdMs");
                        }
                        st.profilerFilter.categoryFilterIndex = static_cast<int>(categoryIt - std::begin(k_profilerCategoryNames));
                        st.profilerFilter.minMsFilter = minMs;
                        if (args.Has("flat")) {
                            st.profilerFilter.flatView = args.GetBool("flat");
                            st.profHistory.autoFit = true;
                        }
                        st.profilerDisplay.historyFrameLimit = frames;
                        st.profilerDisplay.spikeThresholdMs = threshold;
                        st.profilerDisplay.catchSpikes = args.GetBool("catchSpikes", st.profilerDisplay.catchSpikes);
                    }
                    if (args.Has("search")) {
                        std::copy(search.begin(), search.end(), filter);
                        filter[search.size()] = '\0';
                    }
                }
                auto data = OpData::MakeObject();
                data.Set("search", std::string(filter));
                if (memory) {
                    data.Set("tag", st.memHistory.selectedTag);
                    data.Set("autoFit", st.memHistory.autoFit);
                    if (st.memHistory.limits) {
                        const auto& limits = *st.memHistory.limits;
                        data.Set("xMin", limits.X.Min);
                        data.Set("xMax", limits.X.Max);
                        data.Set("yMin", limits.Y.Min);
                        data.Set("yMax", limits.Y.Max);
                    }
                } else {
                    data.Set("category", k_profilerCategoryNames[st.profilerFilter.categoryFilterIndex]);
                    data.Set("minMs", st.profilerFilter.minMsFilter);
                    data.Set("flat", st.profilerFilter.flatView);
                    data.Set("historyFrames", st.profilerDisplay.historyFrameLimit);
                    data.Set("catchSpikes", st.profilerDisplay.catchSpikes);
                    data.Set("spikeThresholdMs", st.profilerDisplay.spikeThresholdMs);
                }
                return OpResult::Data(std::move(data));
            };
            registry.Register(std::move(op));
        }
    }
}

} // namespace fbzz::editor
