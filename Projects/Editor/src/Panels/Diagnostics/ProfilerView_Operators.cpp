/// @file    ProfilerView_Operators.cpp
/// @brief   Profiler の表示設定を AI バスと Operator へ公開する登録関数。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "ProfilerViewInternal.hpp"

#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fbzz::editor::profilerview {

namespace {

constexpr const char* ALL_CATEGORIES = "All"; ///< 分類を絞り込まないことを表す名前。

/// @brief 検索文字列を、大きさの決まった入力欄へ写す。
/// @return 入り切らない、または途中に終端を含むなら false。
template<size_t Capacity>
bool AssignSearch(char (&buffer)[Capacity], const std::string& search)
{
    if (search.size() >= Capacity || search.find('\0') != std::string::npos) {
        return false;
    }
    std::copy(search.begin(), search.end(), buffer);
    buffer[search.size()] = '\0';
    return true;
}

OpData DescribeCpuView(const ProfilerViewState& st)
{
    auto data = OpData::MakeObject();
    data.Set("search", std::string(st.filter.nameFilter));
    data.Set("category", std::string(st.filter.category ? detail::ProfilerCategoryInfo(*st.filter.category).name : ALL_CATEGORIES));
    data.Set("group", std::string(st.filter.group ? detail::ProfilerGroups()[static_cast<size_t>(*st.filter.group)].name : ALL_CATEGORIES));
    data.Set("mode", std::string(CPU_VIEW_MODE_IDS[static_cast<size_t>(st.filter.mode)]));
    data.Set("historyFrames", st.display.historyFrameLimit);
    data.Set("catchSpikes", st.display.catchSpikes);
    data.Set("automaticSpikeThreshold", st.display.automaticSpikeThreshold);
    data.Set("spikeThresholdMs", st.display.spikeThresholdMs);
    return data;
}

OpResult ConfigureCpuView(ProfilerViewState& st, const OpArgs& args)
{
    // 引数を全て確かめてから反映する。途中で失敗したときに、一部だけ変わった状態を残さない。
    auto filter = st.filter;
    auto display = st.display;
    if (args.Has("search") && !AssignSearch(filter.nameFilter, args.GetString("search"))) {
        return OpResult::Err("BAD_ARG", "search");
    }
    if (args.Has("category")) {
        const std::string name = args.GetString("category");
        const auto categories = detail::ProfilerCategories();
        const auto found = std::find_if(categories.begin(), categories.end(), [&](const auto& category) { return name == category.name; });
        if (found == categories.end() && name != ALL_CATEGORIES) {
            return OpResult::Err("BAD_ARG", "category");
        }
        filter.SelectCategory(found == categories.end() ? std::nullopt : std::optional(found->id));
    }
    if (args.Has("group")) {
        const std::string name = args.GetString("group");
        const auto groups = detail::ProfilerGroups();
        const auto found = std::find_if(groups.begin(), groups.end(),
            [&](const auto& group) { return filter.category == group.category && name == group.name; });
        if (found == groups.end() && name != ALL_CATEGORIES) {
            return OpResult::Err("BAD_ARG", "group");
        }
        filter.group = found == groups.end() ? std::nullopt : std::optional(found->id);
    }
    if (args.Has("mode")) {
        const std::string mode = args.GetString("mode");
        const auto found = std::find_if(std::begin(CPU_VIEW_MODE_IDS), std::end(CPU_VIEW_MODE_IDS), [&](const char* id) { return mode == id; });
        if (found == std::end(CPU_VIEW_MODE_IDS)) {
            return OpResult::Err("BAD_ARG", "mode");
        }
        filter.mode = static_cast<CpuViewMode>(std::distance(std::begin(CPU_VIEW_MODE_IDS), found));
    }
    display.historyFrameLimit = args.GetInt("historyFrames", display.historyFrameLimit);
    if (display.historyFrameLimit < 10 || display.historyFrameLimit > 240) {
        return OpResult::Err("BAD_ARG", "historyFrames");
    }
    display.catchSpikes = args.GetBool("catchSpikes", display.catchSpikes);
    if (args.Has("spikeThresholdMs")) {
        display.spikeThresholdMs = args.GetFloat("spikeThresholdMs");
        display.automaticSpikeThreshold = false;
        if (!std::isfinite(display.spikeThresholdMs) || display.spikeThresholdMs < 1.0f || display.spikeThresholdMs > 1000.0f) {
            return OpResult::Err("BAD_ARG", "spikeThresholdMs");
        }
    }
    display.automaticSpikeThreshold = args.GetBool("automaticSpikeThreshold", display.automaticSpikeThreshold);
    st.filter = std::move(filter);
    st.display = display;
    return OpResult::Data(DescribeCpuView(st));
}

OpData DescribeMemoryView(const ProfilerViewState& st)
{
    auto data = OpData::MakeObject();
    data.Set("search", std::string(st.tagFilter));
    data.Set("autoFit", st.memHistory.autoFit);
    if (st.memHistory.limits) {
        const auto& limits = *st.memHistory.limits;
        data.Set("xMin", limits.X.Min);
        data.Set("xMax", limits.X.Max);
        data.Set("yMin", limits.Y.Min);
        data.Set("yMax", limits.Y.Max);
    }
    return data;
}

OpResult ConfigureMemoryView(ProfilerViewState& st, const OpArgs& args)
{
    std::optional<ImPlotRect> limits;
    const bool axis = args.Has("xMin") || args.Has("xMax") || args.Has("yMin") || args.Has("yMax");
    if (axis) {
        // 手動の範囲は両軸を揃えて指定する。自動調整とは同時に使えない。
        const bool complete = args.Has("xMin") && args.Has("xMax") && args.Has("yMin") && args.Has("yMax");
        const float xMin = args.GetFloat("xMin");
        const float xMax = args.GetFloat("xMax");
        const float yMin = args.GetFloat("yMin");
        const float yMax = args.GetFloat("yMax");
        const bool finite = std::isfinite(xMin) && std::isfinite(xMax) && std::isfinite(yMin) && std::isfinite(yMax);
        if (!complete || !finite || args.GetBool("autoFit") || xMax - xMin < 1.0f || yMin < 0.0f || yMin >= yMax) {
            return OpResult::Err("BAD_ARG", "xMin/xMax/yMin/yMax");
        }
        limits.emplace(xMin, xMax, yMin, yMax);
    }
    if (args.Has("search") && !AssignSearch(st.tagFilter, args.GetString("search"))) {
        return OpResult::Err("BAD_ARG", "search");
    }

    st.memHistory.autoFit = !axis && args.GetBool("autoFit", st.memHistory.autoFit);
    st.memHistory.applyLimits = axis;
    if (limits) {
        st.memHistory.limits = limits;
    }
    return OpResult::Data(DescribeMemoryView(st));
}

} // namespace

void RegisterViewOperators(OperatorRegistry& registry)
{
    const auto add = [&registry](const char* id, OpKind kind, const char* description, std::vector<OpParam> params,
                         OpResult (*run)(ProfilerViewState&, const OpArgs&)) {
        EditorOperator op;
        op.id = id;
        op.label = id;
        op.category = "Profiler";
        op.kind = kind;
        op.desc = description;
        op.params = std::move(params);
        op.exec = [run](OpContext& context, const OpArgs& args) { return run(*context.ctx.profilerView, args); };
        registry.Register(std::move(op));
    };

    add("profiler.performance.view.inspect", OpKind::Query, "Returns the CPU tab's filter, view mode, history length and heavy-frame limit.", {},
        [](ProfilerViewState& st, const OpArgs&) { return OpResult::Data(DescribeCpuView(st)); });
    add("profiler.performance.view.configure", OpKind::Action,
        "Sets the CPU tab's filter, view mode, history length and heavy-frame limit. Setting spikeThresholdMs turns the automatic limit off.",
        {
            {"search", OpParamType::String, "Process name filter", false, {}},
            {"category", OpParamType::String, "Profiler category, or All", false, {}},
            {"group", OpParamType::String, "Group inside the category, or All", false, {}},
            {"mode", OpParamType::String, "How the CPU tab lists processes", false, {}, {"ranked", "hierarchy", "timeline"}},
            {"historyFrames", OpParamType::Int, "Frames used for the usual time (10-240)", false, {}},
            {"catchSpikes", OpParamType::Bool, "Keep the heaviest frame", false, {}},
            {"automaticSpikeThreshold", OpParamType::Bool, "Derive the heavy-frame limit from the target fps", false, {}},
            {"spikeThresholdMs", OpParamType::Float, "Heavy-frame limit in ms (1-1000)", false, {}},
        },
        ConfigureCpuView);
    add("profiler.memory.view.inspect", OpKind::Query, "Returns the Memory tab's tag filter and history graph range.", {},
        [](ProfilerViewState& st, const OpArgs&) { return OpResult::Data(DescribeMemoryView(st)); });
    add("profiler.memory.view.configure", OpKind::Action, "Sets the Memory tab's tag filter and history graph range.",
        {
            {"search", OpParamType::String, "Tag filter", false, {}},
            {"autoFit", OpParamType::Bool, "Fit the graph automatically", false, {}},
            {"xMin", OpParamType::Float, "Lower sample index", false, {}},
            {"xMax", OpParamType::Float, "Upper sample index", false, {}},
            {"yMin", OpParamType::Float, "Lower MB bound", false, {}},
            {"yMax", OpParamType::Float, "Upper MB bound", false, {}},
        },
        ConfigureMemoryView);
}

} // namespace fbzz::editor::profilerview

namespace fbzz::editor {

void RegisterProfilerViewOperators(OperatorRegistry& registry)
{
    profilerview::RegisterViewOperators(registry);
}

} // namespace fbzz::editor
