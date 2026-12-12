/// @file    ProfilerOperators.cpp
/// @brief   最新確定値と明示フレームに対する Profiler 診断契約。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <Editor/Op/Diagnostics/ProfilerOperators.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
#include "Profiler/PassiveFrameElapsedCapture.hpp"
#include <Editor/Op/EditorOperator.hpp>
#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <unordered_set>
namespace fbzz::editor {
namespace {
OpData Id(uint64_t value)
{
    return OpData(std::to_string(value));
}
bool ParseId(const std::string& value, uint64_t& result)
{
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    return !value.empty() && parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size();
}
template<class Snapshot> const Snapshot* RequestedFrame(const ProfilerCaptureHistory<Snapshot>& history, const OpArgs& args, bool& valid)
{
    const bool hasSession = args.Has("captureSessionId"), hasSerial = args.Has("applicationFrameSerial");
    valid = hasSession == hasSerial;
    if (!hasSession || !valid) {
        return nullptr;
    }
    uint64_t session = 0, serial = 0;
    valid = ParseId(args.GetString("captureSessionId"), session) && ParseId(args.GetString("applicationFrameSerial"), serial);
    if (!valid) {
        return nullptr;
    }
    for (const auto& frame : history.frames) if (frame->captureSessionId == session && frame->applicationFrameSerial == serial) return frame.get();
    return nullptr;
}
OpData Common(const profiler::ProfileSnapshot& snapshot, uint64_t evicted)
{
    OpData result = OpData::MakeObject();
    result.Set("schemaVersion", OpData(1));
    result.Set("recording", OpData(snapshot.recording));
    result.Set("available", OpData(snapshot.available));
    result.Set("complete", OpData(snapshot.complete));
    result.Set("captureSessionId", Id(snapshot.captureSessionId));
    result.Set("applicationFrameSerial", Id(snapshot.applicationFrameSerial));
    result.Set("frameIndex", Id(snapshot.frameIndex));
    result.Set("recordedSampleCount", OpData(static_cast<int>(snapshot.recordedSampleCount)));
    result.Set("droppedSampleCount", OpData(static_cast<int>(snapshot.droppedSampleCount)));
    result.Set("filteredSampleCount", OpData(snapshot.filteredSampleCount));
    result.Set("sampleCapacity", OpData(snapshot.sampleCapacity));
    result.Set("capacityDroppedSampleCount", OpData(snapshot.capacityDroppedSampleCount));
    result.Set("depthDroppedSampleCount", OpData(snapshot.depthDroppedSampleCount));
    result.Set("descriptorDroppedSampleCount", OpData(snapshot.descriptorDroppedSampleCount));
    result.Set("faultedSampleCount", OpData(snapshot.faultedSampleCount));
    result.Set("abortedSampleCount", OpData(snapshot.abortedSampleCount));
    result.Set("warning", OpData(snapshot.available && (!snapshot.complete || snapshot.droppedSampleCount) ? "Incomplete CPU capture; scope totals and Self are partial. Narrow the collection filter before recording." : ""));
    result.Set("unframedInvocationCount", Id(snapshot.unframedInvocationCount));
    result.Set("historyEvictedFrameCount", Id(evicted));
    return result;
}
OpData Sample(const profiler::ProfileSample& sample)
{
    OpData data = OpData::MakeObject();
    data.Set("sampleId", Id(sample.sampleId));
    data.Set("parentSampleId", Id(sample.parentSampleId));
    data.Set("sampleKey", Id(sample.sampleKey));
    data.Set("startAvailable", OpData(sample.startAvailable));
    data.Set("startOffsetMs", sample.startAvailable ? OpData(sample.startOffsetMs) : OpData{});
    data.Set("inclusiveMs", OpData(sample.inclusiveMs));
    data.Set("selfAvailable", OpData(sample.selfAvailable));
    data.Set("selfMs", sample.selfAvailable ? OpData(sample.selfMs) : OpData{});
    data.Set("depth", OpData(static_cast<int>(sample.depth)));
    data.Set("status", OpData(sample.status == profiler::ProfileSampleStatus::COMPLETE ? "complete" : sample.status == profiler::ProfileSampleStatus::FAULTED ? "faulted" : "aborted"));
    data.Set("sampleKind", OpData(sample.sampleKind == profiler::ProfileSampleKind::TIMED_SCOPE ? "timed_scope" : sample.sampleKind == profiler::ProfileSampleKind::EXTERNAL_DURATION ? "external_duration" : "instant"));
    return data;
}
OpData GpuMetadata(const renderer::GpuProfilerViewMetadata& value)
{
    OpData data = OpData::MakeObject();
    data.Set("applicationFrameSerial", Id(value.applicationFrameSerial));
    data.Set("viewId", Id(value.viewId));
    data.Set("sceneGeneration", Id(value.sceneGeneration));
    data.Set("planGeneration", Id(value.planGeneration));
    data.Set("resourceEpoch", Id(value.resourceEpoch));
    data.Set("width", OpData(static_cast<int>(value.width)));
    data.Set("height", OpData(static_cast<int>(value.height)));
    data.Set("outputId", OpData(static_cast<int>(value.outputId)));
    data.Set("outputGeneration", OpData(static_cast<int>(value.outputGeneration)));
    return data;
}
OpData CaptureFilter(const profiler::PerformanceCaptureFilter& filter)
{
    auto data = OpData::MakeObject();
    data.Set("category", OpData(filter.category));
    data.Set("scope", OpData(filter.scope));
    data.Set("match", OpData("category_exact_scope_case_sensitive_substring"));
    return data;
}
ProfilerHistoryStore& StoreOf(OpContext& context)
{
    return *context.ctx.profilerHistory;
}
OpData BenchmarkComparison(ProfilerHistoryStore& store, const PerformanceBenchmarkReport& report)
{
    const auto* reference = store.BenchmarkReference();
    const auto comparison = ComparePerformanceBenchmarks(reference ? *reference : report, report);
    auto data = OpData::MakeObject();
    data.Set("referenceAvailable", OpData(reference != nullptr));
    data.Set("eligible", OpData(comparison.comparable));
    data.Set("comparable", OpData(reference && comparison.comparable));
    data.Set("referenceLabel", reference ? OpData(reference->label) : OpData{});
    data.Set("cpuP50DeltaMs", reference && comparison.comparable ? OpData(comparison.cpuP50DeltaMs) : OpData{});
    data.Set("cpuP95DeltaMs", reference && comparison.comparable ? OpData(comparison.cpuP95DeltaMs) : OpData{});
    auto warnings = OpData::MakeArray();
    for (const auto& warning : comparison.warnings) {
        warnings.Push(OpData(warning));
    }
    data.Set("warnings", std::move(warnings));
    return data;
}
OpResult PerformanceQuery(ProfilerHistoryStore& store, const OpArgs& args)
{
    const auto& history = store.Performance();
    bool valid = true;
    const auto* requested = RequestedFrame(history, args, valid);
    if (!valid) {
        return OpResult::Err("BAD_ARG", "Specify both frame identifiers as decimal strings.");
    }
    if (args.Has("captureSessionId") && requested == nullptr) {
        return OpResult::Err("NOT_FOUND", "The requested frame is no longer retained.");
    }
    const auto& snapshot = requested != nullptr ? static_cast<const profiler::PerformanceSnapshot&>(*requested) : profiler::Profiler::GetSnapshot();
    const auto& rendering = requested != nullptr ? requested->rendering : renderer::RenderDebugOverlay::GetLastSnapshot();
    auto result = Common(snapshot, history.historyEvictedFrameCount);
    result.Set("retainedFrameCount", OpData(static_cast<int>(history.frames.size())));
    result.Set("captureFilter", CaptureFilter(snapshot.captureFilter));
    result.Set("wallFrameIntervalAvailable", OpData(snapshot.wallFrameIntervalAvailable));
    result.Set("wallFrameIntervalMs", snapshot.wallFrameIntervalAvailable ? OpData(snapshot.wallFrameIntervalMs) : OpData{});
    result.Set("cpuFrameElapsedMs", snapshot.available ? OpData(snapshot.cpuFrameElapsedMs) : OpData{});
    result.Set("scopeRootSumMs", snapshot.available ? OpData(snapshot.scopeRootSumMs) : OpData{});
    result.Set("timingDefinition", OpData("Monotonic elapsed intervals; scope totals may overlap parallel workers."));
    OpData descriptors = OpData::MakeArray();
    for (const auto& descriptor : snapshot.descriptors) {
        auto row = OpData::MakeObject();
        row.Set("sampleKey", Id(descriptor.sampleKey));
        row.Set("name", OpData(descriptor.name));
        row.Set("category", OpData(descriptor.category));
        descriptors.Push(std::move(row));
    }
    result.Set("descriptors", std::move(descriptors));
    OpData samples = OpData::MakeArray();
    const size_t limit = static_cast<size_t>(args.GetInt("limit", 256));
    for (size_t i = 0; i < snapshot.samples.size() && i < limit; ++i) {
        samples.Push(Sample(snapshot.samples[i]));
    }
    result.Set("samples", std::move(samples));
    result.Set("truncated", OpData(snapshot.samples.size() > limit));
    auto gpu = OpData::MakeObject();
    gpu.Set("supported", OpData(rendering.gpuProfiler.supported));
    gpu.Set("available", OpData(rendering.gpuProfiler.available));
    gpu.Set("complete", OpData(rendering.gpuProfiler.complete));
    gpu.Set("physicalFrameSerial", Id(rendering.gpuProfiler.physicalFrameSerial));
    gpu.Set("deviceEpoch", Id(rendering.gpuProfiler.deviceEpoch));
    gpu.Set("recordedPassCount", OpData(static_cast<int>(rendering.gpuProfiler.recordedPassCount)));
    gpu.Set("droppedPassCount", OpData(static_cast<int>(rendering.gpuProfiler.droppedPassCount)));
    gpu.Set("totalGpuTimeAvailable", OpData(false));
    gpu.Set("totalGpuMs", OpData{});
    gpu.Set("strictCpuGpuJoined", OpData(false));
    gpu.Set("currentView", GpuMetadata(rendering.gpuCurrentView));
    OpData passes = OpData::MakeArray();
    for (const auto& pass : rendering.gpuProfiler.passes) {
        auto row = OpData::MakeObject();
        row.Set("name", OpData(pass.name));
        row.Set("available", OpData(pass.available));
        row.Set("gpuMs", pass.available ? OpData(pass.gpuMs) : OpData{});
        row.Set("metadata", GpuMetadata(pass.metadata));
        row.Set("physicalFrameSerial", Id(pass.physicalFrameSerial));
        row.Set("deviceEpoch", Id(pass.deviceEpoch));
        row.Set("age", snapshot.applicationFrameSerial >= pass.metadata.applicationFrameSerial ? Id(snapshot.applicationFrameSerial - pass.metadata.applicationFrameSerial) : OpData{});
        passes.Push(std::move(row));
    }
    gpu.Set("passes", std::move(passes));
    result.Set("gpu", std::move(gpu));
    auto stats = OpData::MakeObject();
    stats.Set("drawCalls", OpData(rendering.renderStats.drawCalls));
    stats.Set("triangleCount", OpData(rendering.renderStats.triangleCount));
    stats.Set("gpuDeterminedDrawCalls", OpData(rendering.renderStats.gpuDeterminedDrawCalls));
    stats.Set("totalObjects", OpData(rendering.renderStats.totalObjects));
    stats.Set("frustumCulled", OpData(rendering.renderStats.frustumCulled));
    stats.Set("occlusionCulled", OpData(rendering.renderStats.occlusionCulled));
    stats.Set("distanceCulled", OpData(rendering.renderStats.distanceCulled));
    const bool renderingAvailable = rendering.width != 0 && rendering.height != 0;
    stats.Set("available", OpData(renderingAvailable));
    stats.Set("frustumCullingEnabled", renderingAvailable ? OpData(rendering.renderStats.frustumCullingEnabled) : OpData{});
    stats.Set("occlusionCullingEnabled", renderingAvailable ? OpData(rendering.renderStats.occlusionCullingEnabled) : OpData{});
    stats.Set("smallObjectCulled", OpData(rendering.renderStats.smallObjectCulled));
    stats.Set("gpuVisibilityUnknownObjects", OpData(rendering.renderStats.gpuVisibilityUnknownObjects));
    stats.Set("gpuVisibilityEstimatedObjects", OpData(rendering.renderStats.gpuVisibilityEstimatedObjects));
    const bool visibilityComplete=rendering.renderStats.gpuVisibilityUnknownObjects==0;
    stats.Set("visibleObjectsComplete", OpData(visibilityComplete));
    stats.Set("knownVisibleObjects", OpData(rendering.renderStats.KnownVisibleObjects()));
    stats.Set("visibleObjects", visibilityComplete ? OpData(rendering.renderStats.KnownVisibleObjects()) : OpData{});
    result.Set("rendering", std::move(stats));
    return OpResult::Data(std::move(result));
}
OpResult ScriptQuery(ProfilerHistoryStore& store, const OpArgs& args)
{
    const auto& history = store.Script();
    bool valid = true;
    const auto* requested = RequestedFrame(history, args, valid);
    if (!valid) {
        return OpResult::Err("BAD_ARG", "Specify both frame identifiers as decimal strings.");
    }
    if (args.Has("captureSessionId") && requested == nullptr) {
        return OpResult::Err("NOT_FOUND", "The requested frame is no longer retained.");
    }
    const auto& snapshot = requested != nullptr ? *requested : scene::ScriptProfiler::GetSnapshot();
    ScriptProfileFilter filter;
    filter.name = args.GetString("name");
    filter.type = args.GetString("type");
    filter.instance = args.GetString("instance");
    filter.callback = args.GetString("callback");
    filter.mode = args.GetString("mode");
    if (args.Has("scene") && !ParseId(args.GetString("scene"), filter.sceneGeneration)) {
        return OpResult::Err("BAD_ARG", "scene must be a decimal generation.");
    }
    if (!filter.callback.empty()) {
        bool known = false;
        for (int i = 0; i <= static_cast<int>(scene::ScriptCallbackKind::EVENT_HANDLER); ++i) {
            known = known || filter.callback == scene::ScriptProfiler::GetCallbackName(static_cast<scene::ScriptCallbackKind>(i));
        }
        if (!known) {
            return OpResult::Err("BAD_ARG", "Unknown callback.");
        }
    }
    auto result = Common(snapshot, history.historyEvictedFrameCount);
    result.Set("retainedFrameCount", OpData(static_cast<int>(history.frames.size())));
    result.Set("transitionFrame", OpData(snapshot.transitionFrame));
    result.Set("timingDefinition", OpData("Inclusive contains nested Script calls; Self retains Engine API cost."));
    OpData contexts = OpData::MakeArray();
    for (const auto& context : snapshot.contexts) {
        auto row = OpData::MakeObject();
        row.Set("executionContextId", Id(context.executionContextId));
        row.Set("runtimeEpoch", Id(context.runtimeEpoch));
        row.Set("sceneGeneration", Id(context.sceneGeneration));
        row.Set("dllGeneration", Id(context.dllGeneration));
        row.Set("mode", OpData(scene::ScriptProfiler::GetModeName(context.mode)));
        contexts.Push(std::move(row));
    }
    result.Set("contexts", std::move(contexts));
    OpData descriptors = OpData::MakeArray();
    for (const auto& descriptor : snapshot.descriptors) {
        auto row = OpData::MakeObject();
        row.Set("sampleKey", Id(descriptor.sampleKey));
        row.Set("executionContextId", Id(descriptor.executionContextId));
        row.Set("typeId", Id(descriptor.typeId));
        row.Set("type", OpData(descriptor.typeName));
        row.Set("callback", OpData(scene::ScriptProfiler::GetCallbackName(descriptor.callbackKind)));
        row.Set("label", OpData(descriptor.callbackLabel));
        row.Set("instance", OpData(descriptor.inspectionId));
        row.Set("objectInstanceId", OpData(descriptor.instanceId));
        row.Set("objectName", OpData(descriptor.objectName));
        descriptors.Push(std::move(row));
    }
    result.Set("descriptors", std::move(descriptors));
    const auto groupBy = args.GetString("groupBy", "instance");
    const size_t limit = static_cast<size_t>(args.GetInt("limit", 256));
    OpData output = OpData::MakeArray();
    bool truncated = false;
    if (groupBy == "call_tree") {
        std::unordered_map<uint64_t, const profiler::ProfileSample*> index;
        for (const auto& sample : snapshot.samples) {
            index[sample.sampleId] = &sample;
        }
        std::unordered_set<uint64_t> included;
        for (const auto& sample : snapshot.samples) {
            const auto* descriptor = FindScriptDescriptor(snapshot, sample.sampleKey);
            const auto* context = descriptor != nullptr ? FindScriptContext(snapshot, descriptor->executionContextId) : nullptr;
            if (context == nullptr || !MatchesScriptProfile(*descriptor, *context, filter)) {
                continue;
            }
            std::vector<uint64_t> ancestry;
            uint64_t id = sample.sampleId;
            while (id != 0 && !included.contains(id)) {
                const auto found = index.find(id);
                if (found == index.end()) {
                    break;
                }
                ancestry.push_back(id);
                id = found->second->parentSampleId;
            }
            if (included.size() + ancestry.size() > limit) {
                truncated = true;
                continue;
            }
            included.insert(ancestry.begin(), ancestry.end());
        }
        for (const auto& sample : snapshot.samples) if (included.contains(sample.sampleId)) output.Push(Sample(sample));
        result.Set("samples", std::move(output));
    } else {
        const auto group = groupBy == "type" ? ScriptProfileGroup::TYPE : groupBy == "callback" ? ScriptProfileGroup::CALLBACK_KIND : ScriptProfileGroup::INSTANCE;
        auto rows = AggregateScriptProfiles({&snapshot}, group, filter);
        const auto sort = args.GetString("sort", "self");
        const auto metric = [&](const ScriptProfileRow& row) { return sort == "inclusive" ? row.inclusiveMs : sort == "calls"  ? static_cast<double>(row.calls)
                                                                                                          : sort == "max_call" ? row.maxCallMs
                                                                                                                               : row.selfMs; };
        std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return sort == "name" ? a.descriptor.typeName < b.descriptor.typeName : metric(a) > metric(b); });
        for (size_t i = 0; i < rows.size() && i < limit; ++i) {
            const auto& row = rows[i];
            auto data = OpData::MakeObject();
            data.Set("sampleKey", Id(row.descriptor.sampleKey));
            data.Set("executionContextId", Id(row.context.executionContextId));
            data.Set("typeId", Id(row.descriptor.typeId));
            data.Set("type", OpData(row.descriptor.typeName));
            data.Set("callback", group == ScriptProfileGroup::TYPE ? OpData{} : OpData(scene::ScriptProfiler::GetCallbackName(row.descriptor.callbackKind)));
            data.Set("instance", group == ScriptProfileGroup::INSTANCE ? OpData(row.descriptor.inspectionId) : OpData{});
            const bool inclusiveAvailable = row.completedCalls != 0;
            const bool selfAvailable = inclusiveAvailable && row.selfAvailable;
            data.Set("inclusiveAvailable", OpData(inclusiveAvailable));
            data.Set("inclusiveMs", inclusiveAvailable ? OpData(row.inclusiveMs) : OpData{});
            data.Set("selfAvailable", OpData(selfAvailable));
            data.Set("selfMs", selfAvailable ? OpData(row.selfMs) : OpData{});
            data.Set("calls", Id(row.calls));
            data.Set("faults", Id(row.faults));
            data.Set("faultElapsedMs", OpData(row.faultElapsedMs));
            data.Set("avgPerCallMs", row.completedCalls ? OpData(row.avgPerCallMs) : OpData{});
            data.Set("avgPerFrameMs", row.validFrames ? OpData(row.avgPerFrameMs) : OpData{});
            data.Set("maxCallMs", row.completedCalls ? OpData(row.maxCallMs) : OpData{});
            data.Set("peakFrameMs", row.validFrames ? OpData(row.peakFrameMs) : OpData{});
            data.Set("validFrameCount", Id(row.validFrames));
            data.Set("excludedFrameCount", Id(row.excludedFrames));
            data.Set("shareAvailable", OpData(row.shareAvailable));
            data.Set("share", row.shareAvailable ? OpData(row.share) : OpData{});
            output.Push(std::move(data));
        }
        truncated = rows.size() > limit;
        result.Set("rows", std::move(output));
    }
    result.Set("groupBy", OpData(groupBy));
    result.Set("truncated", OpData(truncated));
    return OpResult::Data(std::move(result));
}
OpResult MemoryQuery(ProfilerHistoryStore& store, const OpArgs& args)
{
    const auto& history = store.Memory();
    bool valid = true;
    const auto* requested = RequestedFrame(history, args, valid);
    if (!valid) {
        return OpResult::Err("BAD_ARG", "Specify both frame identifiers as decimal strings.");
    }
    if (args.Has("captureSessionId") && requested == nullptr) {
        return OpResult::Err("NOT_FOUND", "The requested memory frame is no longer retained.");
    }
    MemoryProfileSnapshot empty;
    const auto& snapshot = requested != nullptr ? *requested : !history.frames.empty() ? *history.frames.back() : empty;
    auto result = Common(snapshot, history.historyEvictedFrameCount);
    result.Set("recording", OpData(store.IsMemoryRecording()));
    result.Set("retainedFrameCount", OpData(static_cast<int>(history.frames.size())));
    result.Set("trackingScope", OpData("Tracked allocations and GPU resources; process-wide memory is not measured."));
    auto tags = OpData::MakeArray();
    const size_t limit = static_cast<size_t>(args.GetInt("limit", 256));
    for (size_t i = 0; i < snapshot.tags.size() && i < limit; ++i) {
        const auto& tag = snapshot.tags[i];
        auto row = OpData::MakeObject();
        row.Set("name", OpData(tag.name));
        row.Set("usedBytes", Id(tag.stats.used));
        row.Set("peakBytes", Id(tag.stats.peakUsed));
        row.Set("capacityBytes", Id(tag.stats.capacity));
        row.Set("activeCount", Id(tag.stats.activeCount));
        row.Set("allocationCount", Id(tag.stats.allocationCount));
        row.Set("freeCount", Id(tag.stats.freeCount));
        tags.Push(std::move(row));
    }
    result.Set("tags", std::move(tags));
    result.Set("truncated", OpData(snapshot.tags.size() > limit));
    return OpResult::Data(std::move(result));
}
OpParam StringParam(const char* name, std::vector<std::string> choices = {})
{
    OpParam param;
    param.name = name;
    param.type = OpParamType::String;
    param.required = false;
    param.enumValues = std::move(choices);
    return param;
}
const char* BenchmarkState(PerformanceBenchmarkState state)
{
    switch (state) {
    case PerformanceBenchmarkState::WARMUP:
        return "warmup";
    case PerformanceBenchmarkState::SAMPLING:
        return "sampling";
    case PerformanceBenchmarkState::COMPLETE:
        return "complete";
    case PerformanceBenchmarkState::FAILED:
        return "failed";
    case PerformanceBenchmarkState::CANCELLED:
        return "cancelled";
    default:
        return "idle";
    }
}
const char* BenchmarkFailure(PerformanceBenchmarkFailure failure)
{
    switch (failure) {
    case PerformanceBenchmarkFailure::SESSION_CHANGED:
        return "capture_session_changed";
    case PerformanceBenchmarkFailure::FRAME_ORDER_CHANGED:
        return "frame_serial_moved_backwards";
    case PerformanceBenchmarkFailure::RECORDING_STOPPED:
        return "performance_recording_stopped";
    default:
        return "";
    }
}
OpData BenchmarkStatus(ProfilerHistoryStore& store)
{
    const auto& capture = store.Benchmark();
    const auto& status = capture.Status();
    auto data = OpData::MakeObject();
    data.Set("schemaVersion", OpData(1));
    data.Set("label", OpData(capture.Label()));
    data.Set("state", OpData(BenchmarkState(status.state)));
    data.Set("active", OpData(capture.IsActive()));
    data.Set("failure", OpData(BenchmarkFailure(status.failure)));
    data.Set("captureSessionId", Id(status.captureSessionId));
    data.Set("warmupFrames", OpData(static_cast<int64_t>(status.warmupFrames)));
    data.Set("warmedFrames", OpData(static_cast<int64_t>(status.warmedFrames)));
    data.Set("sampleFrames", OpData(static_cast<int64_t>(status.sampleFrames)));
    data.Set("capturedFrames", OpData(static_cast<int64_t>(status.capturedFrames)));
    data.Set("incompleteFrames", OpData(static_cast<int64_t>(status.incompleteFrames)));
    data.Set("droppedSampleCount", Id(status.droppedSampleCount));
    data.Set("missingFrameCount", Id(status.missingFrameCount));
    const auto report = capture.Report();
    auto conditions = OpData::MakeObject();
    conditions.Set("scenario", OpData(report.conditions.scenario));
    conditions.Set("camera", OpData(report.conditions.camera));
    conditions.Set("configuration", OpData(report.conditions.configuration));
    conditions.Set("declaredByCaller", OpData(true));
    conditions.Set("renderingMetadataAvailable", OpData(report.renderingMetadataAvailable));
    conditions.Set("width", OpData(report.width));
    conditions.Set("height", OpData(report.height));
    conditions.Set("sceneGeneration", Id(report.sceneGeneration));
    conditions.Set("changedWhileSampling", OpData(report.renderingConditionsChanged));
    data.Set("conditions", std::move(conditions));
    data.Set("captureFilter", CaptureFilter(report.captureFilter));
    data.Set("comparison", BenchmarkComparison(store, report));
    return data;
}
OpData BenchmarkDistribution(const PerformanceBenchmarkDistribution& value)
{
    auto data = OpData::MakeObject();
    data.Set("available", OpData(value.count != 0));
    data.Set("count", OpData(static_cast<int64_t>(value.count)));
    data.Set("p50Ms", value.count ? OpData(value.p50Ms) : OpData{});
    data.Set("p95Ms", value.count ? OpData(value.p95Ms) : OpData{});
    data.Set("p99Ms", value.count ? OpData(value.p99Ms) : OpData{});
    data.Set("maxMs", value.count ? OpData(value.maxMs) : OpData{});
    return data;
}
OpData BenchmarkPhysicsRow(const PhysicsBenchmarkRow& value)
{
    auto data = OpData::MakeObject();
    data.Set("complete", OpData(value.complete));
    data.Set("stepCount", OpData(value.stepCount));
    data.Set("faultedScopeCount", OpData(value.faultedScopeCount));
    data.Set("abortedScopeCount", OpData(value.abortedScopeCount));
    data.Set("invalidScopeCount", OpData(value.invalidScopeCount));
    auto scopes = OpData::MakeObject();
    for (size_t index = 0; index < PHYSICS_BENCHMARK_SCOPE_COUNT; ++index) {
        const auto& sample = value.scopes[index];
        auto scope = OpData::MakeObject();
        scope.Set("calls", OpData(sample.calls));
        scope.Set("totalMs", OpData(sample.totalMs));
        scopes.Set(PhysicsBenchmarkScopeName(static_cast<PhysicsBenchmarkScope>(index)), std::move(scope));
    }
    data.Set("scopes", std::move(scopes));
    return data;
}
OpData BenchmarkPhysicsSummary(const PhysicsBenchmarkSummary& value)
{
    auto data = OpData::MakeObject();
    data.Set("available", OpData(value.validFrames != 0));
    data.Set("timingDefinition", OpData("Completed timed Physics scopes in complete, undropped frames; World::Step calls count fixed steps, not internal substeps. Inclusive stage totals overlap PhysicsSystem and World::Step."));
    data.Set("perStepDistributionDefinition", OpData("Per-frame totalMs / completed World::Step calls for frames with at least one step. Zero-step frames contribute zero to frameMs only. meanMsPerStep weights all valid steps."));
    data.Set("summaryIncludesIncompleteFrames", OpData(false));
    data.Set("observedStepCount", Id(value.observedStepCount));
    data.Set("stepCount", Id(value.stepCount));
    data.Set("validFrames", Id(value.validFrames));
    data.Set("excludedFrames", Id(value.excludedFrames));
    data.Set("zeroStepFrames", Id(value.zeroStepFrames));
    data.Set("multiStepFrames", Id(value.multiStepFrames));
    data.Set("faultedScopeCount", Id(value.faultedScopeCount));
    data.Set("abortedScopeCount", Id(value.abortedScopeCount));
    data.Set("invalidScopeCount", Id(value.invalidScopeCount));
    auto scopes = OpData::MakeObject();
    for (size_t index = 0; index < PHYSICS_BENCHMARK_SCOPE_COUNT; ++index) {
        const auto& summary = value.scopes[index];
        auto scope = OpData::MakeObject();
        scope.Set("calls", Id(summary.calls));
        scope.Set("totalMs", OpData(summary.totalMs));
        scope.Set("meanMsPerStepAvailable", OpData(value.stepCount != 0));
        scope.Set("meanMsPerStep", value.stepCount ? OpData(summary.totalMs / value.stepCount) : OpData{});
        scope.Set("frameMs", BenchmarkDistribution(summary.frameMs));
        scope.Set("msPerStep", BenchmarkDistribution(summary.msPerStep));
        scopes.Set(PhysicsBenchmarkScopeName(static_cast<PhysicsBenchmarkScope>(index)), std::move(scope));
    }
    data.Set("scopes", std::move(scopes));
    return data;
}
OpResult BenchmarkResult(ProfilerHistoryStore& store, const OpArgs& args)
{
    const auto& capture = store.Benchmark();
    if (capture.Status().state != PerformanceBenchmarkState::COMPLETE) {
        return OpResult::Err("NOT_COMPLETE", "The benchmark must complete before results are read.");
    }
    const int offset = args.GetInt("offset", 0), count = args.GetInt("count", 256);
    if (offset < 0 || count <= 0 || static_cast<size_t>(offset) > capture.Rows().size()) {
        return OpResult::Err("BAD_ARG", "offset must address the result and count must be positive.");
    }
    auto data = BenchmarkStatus(store);
    data.Set("timingDefinition", OpData("Completed application CPU frames; wall intervals include frame pacing. The capture window is independent of C# callbacks."));
    data.Set("percentileMethod", OpData("nearest_rank"));
    data.Set("summaryIncludesIncompleteFrames", OpData(true));
    data.Set("cpu", BenchmarkDistribution(capture.CpuSummary()));
    data.Set("wall", BenchmarkDistribution(capture.WallSummary()));
    data.Set("physics", BenchmarkPhysicsSummary(capture.PhysicsSummary()));
    data.Set("offset", OpData(offset));
    auto rows = OpData::MakeArray();
    const size_t first = static_cast<size_t>(offset);
    const size_t pageCount = (std::min)(static_cast<size_t>(count), capture.Rows().size() - first);
    for (size_t index = first; index < first + pageCount; ++index) {
        const auto& frame = capture.Rows()[index];
        auto row = OpData::MakeObject();
        row.Set("captureSessionId", Id(frame.captureSessionId));
        row.Set("applicationFrameSerial", Id(frame.applicationFrameSerial));
        row.Set("complete", OpData(frame.complete));
        row.Set("droppedSampleCount", OpData(frame.droppedSampleCount));
        row.Set("filteredSampleCount", OpData(frame.filteredSampleCount));
        row.Set("recordedSampleCount", OpData(frame.recordedSampleCount));
        row.Set("sampleCapacity", OpData(frame.sampleCapacity));
        row.Set("cpuFrameElapsedAvailable", OpData(frame.cpuFrameElapsedAvailable));
        row.Set("cpuFrameElapsedMs", frame.cpuFrameElapsedAvailable ? OpData(frame.cpuFrameElapsedMs) : OpData{});
        row.Set("wallFrameIntervalAvailable", OpData(frame.wallFrameIntervalAvailable));
        row.Set("wallFrameIntervalMs", frame.wallFrameIntervalAvailable ? OpData(frame.wallFrameIntervalMs) : OpData{});
        row.Set("renderingAvailable", OpData(frame.renderingAvailable));
        row.Set("drawCalls", frame.renderingAvailable ? OpData(frame.drawCalls) : OpData{});
        row.Set("triangleCount", frame.renderingAvailable ? OpData(frame.triangleCount) : OpData{});
        row.Set("physics", BenchmarkPhysicsRow(frame.physics));
        rows.Push(std::move(row));
    }
    data.Set("rows", std::move(rows));
    data.Set("count", OpData(static_cast<int64_t>(pageCount)));
    data.Set("nextOffset", OpData(static_cast<int64_t>(first + pageCount)));
    data.Set("hasMore", OpData(first + pageCount < capture.Rows().size()));
    return OpResult::Data(std::move(data));
}

OpData PassiveWitness(const profiler::detail::ApplicationFrameElapsedModeWitness& mode)
{
    auto data = OpData::MakeObject();
    data.Set("nativeRecording", OpData(mode.nativeRecording));
    data.Set("nativeRecordingRequested", OpData(mode.nativeRecordingRequested));
    data.Set("scriptRecording", OpData(mode.scriptRecording));
    data.Set("nativeSession", Id(mode.nativeSession));
    data.Set("scriptSession", Id(mode.scriptSession));
    data.Set("runtimeEpoch", Id(mode.runtimeEpoch));
    data.Set("dllGeneration", Id(mode.dllGeneration));
    return data;
}
OpData PassiveFrame(const profiler::detail::ApplicationFrameElapsedSnapshot& frame)
{
    auto data = OpData::MakeObject();
    data.Set("observerSessionId", Id(frame.observerSessionId));
    data.Set("applicationFrameSerial", Id(frame.applicationFrameSerial));
    data.Set("publicationOrdinal", Id(frame.publicationOrdinal));
    data.Set("available", OpData(frame.available));
    data.Set("complete", OpData(frame.complete));
    data.Set("beginWitness", PassiveWitness(frame.beginMode));
    data.Set("endWitnessAvailable", OpData(frame.endModeAvailable));
    data.Set("endWitness", frame.endModeAvailable ? PassiveWitness(frame.endMode) : OpData{});
    const auto boundary = frame.boundary;
    data.Set("boundary", OpData(boundary == profiler::detail::ApplicationFrameElapsedBoundary::NORMAL ? "normal"
        : boundary == profiler::detail::ApplicationFrameElapsedBoundary::WINDOW_CLOSE ? "window_close"
        : boundary == profiler::detail::ApplicationFrameElapsedBoundary::REPLACED_BEGIN ? "replaced_begin" : "invalid_clock"));
    data.Set("cpuFrameElapsedAvailable", OpData(frame.cpuFrameElapsedAvailable));
    data.Set("cpuFrameElapsedMs", frame.cpuFrameElapsedAvailable ? OpData(frame.cpuFrameElapsedMs) : OpData{});
    data.Set("wallFrameIntervalAvailable", OpData(frame.wallFrameIntervalAvailable));
    data.Set("wallFrameIntervalMs", frame.wallFrameIntervalAvailable ? OpData(frame.wallFrameIntervalMs) : OpData{});
    return data;
}
const char* PassiveFailure(PassiveFrameElapsedFailure failure)
{
    switch (failure) {
    case PassiveFrameElapsedFailure::MODE_CHANGED:
        return "recording_mode_changed";
    case PassiveFrameElapsedFailure::SESSION_CHANGED:
        return "session_or_runtime_epoch_changed";
    case PassiveFrameElapsedFailure::FRAME_ORDER_CHANGED:
        return "frame_or_publication_order_changed";
    case PassiveFrameElapsedFailure::PLAY_CHANGED:
        return "ordinary_play_stopped_or_paused";
    default:
        return "";
    }
}
OpData PassiveStatus(ProfilerHistoryStore& store)
{
    const auto& capture = store.PassiveCapture();
    const auto& report = capture.Report();
    const auto& status = report.status;
    auto data = OpData::MakeObject();
    data.Set("schemaVersion", OpData(1));
    data.Set("instrumentationMode", OpData(PASSIVE_FRAME_ELAPSED_MODE));
    data.Set("label", OpData(report.label));
    data.Set("state", OpData(BenchmarkState(status.state)));
    data.Set("active", OpData(capture.IsActive()));
    data.Set("failure", OpData(PassiveFailure(status.failure)));
    data.Set("observerSessionId", Id(status.observerSessionId));
    data.Set("warmupFrames", OpData(static_cast<int64_t>(status.warmupFrames)));
    data.Set("warmedFrames", OpData(static_cast<int64_t>(status.warmedFrames)));
    data.Set("sampleFrames", OpData(static_cast<int64_t>(status.sampleFrames)));
    data.Set("capturedFrames", OpData(static_cast<int64_t>(status.capturedFrames)));
    data.Set("incompleteFrames", OpData(static_cast<int64_t>(status.incompleteFrames)));
    data.Set("missingFrameCount", Id(status.missingFrameCount));
    data.Set("missingPublicationCount", Id(status.missingPublicationCount));
    data.Set("missingRenderingMetadataFrames", OpData(static_cast<int64_t>(status.missingRenderingMetadataFrames)));
    data.Set("missingWarmupRenderingMetadataFrames", OpData(static_cast<int64_t>(status.missingWarmupRenderingMetadataFrames)));
    data.Set("baselineWitnessAvailable", OpData(status.observerSessionId != 0));
    data.Set("baselineWitness", status.observerSessionId != 0 ? PassiveWitness(report.baselineMode) : OpData{});
    data.Set("failureFrame", report.failureFrameAvailable ? PassiveFrame(report.failureFrame) : OpData{});
    auto conditions = OpData::MakeObject();
    conditions.Set("scenario", OpData(report.conditions.scenario));
    conditions.Set("camera", OpData(report.conditions.camera));
    conditions.Set("configuration", OpData(report.conditions.configuration));
    conditions.Set("runtimeHash", OpData(report.conditions.runtimeHash));
    conditions.Set("scenarioHash", OpData(report.conditions.scenarioHash));
    conditions.Set("declaredByCaller", OpData(true));
    conditions.Set("renderingMetadataAvailable", OpData(report.renderingMetadataAvailable));
    conditions.Set("renderingMetadata", report.renderingMetadataAvailable ? GpuMetadata(report.rendering) : OpData{});
    conditions.Set("changedWhileSampling", OpData(report.renderingConditionsChanged));
    data.Set("conditions", std::move(conditions));
    const auto* reference = store.PassiveReference();
    const bool eligible = IsPassiveFrameElapsedEligible(report);
    const bool comparable = reference != nullptr && ArePassiveFrameElapsedComparable(*reference, report);
    auto comparison = OpData::MakeObject();
    comparison.Set("eligible", OpData(eligible));
    comparison.Set("comparable", OpData(comparable));
    comparison.Set("referenceAvailable", OpData(reference != nullptr));
    comparison.Set("referenceLabel", reference ? OpData(reference->label) : OpData{});
    comparison.Set("cpuP50DeltaMs", comparable ? OpData(report.cpu.p50Ms - reference->cpu.p50Ms) : OpData{});
    comparison.Set("wallP50DeltaMs", comparable ? OpData(report.wall.p50Ms - reference->wall.p50Ms) : OpData{});
    comparison.Set("wallP95DeltaMs", comparable ? OpData(report.wall.p95Ms - reference->wall.p95Ms) : OpData{});
    comparison.Set("wallP99DeltaMs", comparable ? OpData(report.wall.p99Ms - reference->wall.p99Ms) : OpData{});
    auto warnings = OpData::MakeArray();
    if (status.state != PerformanceBenchmarkState::COMPLETE) {
        warnings.Push(OpData("Capture is not complete."));
    }
    if (status.incompleteFrames) {
        warnings.Push(OpData("Incomplete application boundaries are retained."));
    }
    if (status.missingFrameCount || status.missingPublicationCount) {
        warnings.Push(OpData("Application frames or observer publications are missing."));
    }
    if (report.cpu.count != status.sampleFrames || report.wall.count != status.sampleFrames) {
        warnings.Push(OpData("Timing values are unavailable."));
    }
    if (!report.renderingMetadataAvailable || status.missingRenderingMetadataFrames || status.missingWarmupRenderingMetadataFrames || report.renderingConditionsChanged) {
        warnings.Push(OpData("Same-serial rendering provenance is unavailable or changed; raw wall values do not establish a same-view comparison."));
    }
    if (report.conditions.scenario.empty() || report.conditions.camera.empty() || report.conditions.configuration.empty()
        || report.conditions.runtimeHash.empty() || report.conditions.scenarioHash.empty()) {
        warnings.Push(OpData("Declare scenario, camera, configuration and actual runtime/scenario hashes."));
    }
    if (reference && eligible && !comparable) {
        warnings.Push(OpData("Reference conditions, completeness or observed rendering provenance differ."));
    }
    comparison.Set("warnings", std::move(warnings));
    data.Set("comparison", std::move(comparison));
    return data;
}
OpData PassiveDistribution(const PassiveFrameElapsedDistribution& value)
{
    auto data = BenchmarkDistribution(value);
    const bool available = value.available && value.count != 0;
    data.Set("available", OpData(available));
    if (!available) {
        for (const char* field : {"p50Ms", "p95Ms", "p99Ms", "maxMs"}) {
            data.Set(field, OpData{});
        }
    }
    return data;
}
OpResult PassiveResult(ProfilerHistoryStore& store, const OpArgs& args)
{
    const auto& capture = store.PassiveCapture();
    const auto& report = capture.Report();
    if (report.status.state != PerformanceBenchmarkState::COMPLETE) {
        return OpResult::Err("NOT_COMPLETE", "Complete the passive capture before reading rows.");
    }
    const int offset = args.GetInt("offset", 0), count = args.GetInt("count", 256);
    if (offset < 0 || count < 1 || count > 256 || static_cast<size_t>(offset) > capture.Rows().size()) {
        return OpResult::Err("BAD_ARG", "offset must address the result; count must be 1..256.");
    }
    auto data = PassiveStatus(store);
    data.Set("timingDefinition", OpData("CPU: existing common Begin through after Script End, before Native End. Wall: consecutive real common Begin timestamps, including waits/pacing outside CPU boundaries."));
    data.Set("percentileMethod", OpData("nearest_rank"));
    data.Set("summaryIncludesIncompleteFrames", OpData(true));
    data.Set("cpu", PassiveDistribution(report.cpu));
    data.Set("wall", PassiveDistribution(report.wall));
    auto scopes = OpData::MakeObject();
    scopes.Set("available", OpData(false));
    scopes.Set("complete", OpData{});
    scopes.Set("recordedSampleCount", OpData{});
    scopes.Set("droppedSampleCount", OpData{});
    scopes.Set("sampleCapacity", OpData{});
    data.Set("scopeMeasurement", std::move(scopes));
    auto physics = OpData::MakeObject();
    physics.Set("available", OpData(false));
    physics.Set("stepCount", OpData{});
    physics.Set("scopes", OpData{});
    data.Set("physics", std::move(physics));
    auto gpu = OpData::MakeObject();
    gpu.Set("totalGpuTimeAvailable", OpData(false));
    gpu.Set("totalGpuMs", OpData{});
    data.Set("gpu", std::move(gpu));
    const size_t first = static_cast<size_t>(offset);
    const size_t pageCount = (std::min)(static_cast<size_t>(count), capture.Rows().size() - first);
    auto rows = OpData::MakeArray();
    for (size_t index = first; index < first + pageCount; ++index) {
        const auto& frame = capture.Rows()[index];
        auto row = PassiveFrame(frame.elapsed);
        row.Set("renderingAvailable", OpData(frame.renderingAvailable));
        row.Set("renderingMetadata", frame.renderingAvailable ? GpuMetadata(frame.rendering) : OpData{});
        row.Set("drawCalls", frame.renderingAvailable ? OpData(frame.drawCalls) : OpData{});
        row.Set("triangleCount", frame.renderingAvailable ? OpData(frame.triangleCount) : OpData{});
        rows.Push(std::move(row));
    }
    data.Set("offset", OpData(offset));
    data.Set("count", OpData(static_cast<int64_t>(pageCount)));
    data.Set("nextOffset", OpData(static_cast<int64_t>(first + pageCount)));
    data.Set("hasMore", OpData(first + pageCount < capture.Rows().size()));
    data.Set("rows", std::move(rows));
    return OpResult::Data(std::move(data));
}

}
void RegisterProfilerOperators(OperatorRegistry& registry)
{
    RegisterProfilerViewOperators(registry);
    for (const char* kind : {"performance", "script", "memory"}) {
        for (const bool control : {false, true}) {
            const std::string domain = kind;
            EditorOperator op;
            op.id = "profiler." + domain + (control ? ".history_control" : ".history");
            op.label = op.id;
            op.category = "Profiler";
            op.kind = control ? OpKind::Action : OpKind::Query;
            op.desc = "Retained frames and the selection state on screen. history_control is freeze/resume/capture/select/clear. For select, specify a captureSessionId/applicationFrameSerial pair.";
            if (control) {
                OpParam action;
                action.name = "action";
                action.enumValues = {"freeze", "resume", "capture", "select", "clear"};
                op.params.push_back(action);
            }
            op.params.push_back(StringParam("captureSessionId"));
            op.params.push_back(StringParam("applicationFrameSerial"));
            op.exec = [domain, control](OpContext& context, const OpArgs& args) {
                const auto run = [&](auto& history) -> OpResult {
                    const auto action = args.GetString("action");
                    if (control) {
                        if (domain == "performance" && StoreOf(context).Benchmark().IsActive() && action == "clear") {
                            return OpResult::Err("BENCHMARK_ACTIVE", "Cancel the benchmark before clearing its history.");
                        }
                        if (action == "select") {
                            bool valid = true;
                            const auto* selected = RequestedFrame(history, args, valid);
                            if (!valid || !selected) {
                                return OpResult::Err("FRAME_NOT_FOUND", "Specify the session/serial of a retained frame.");
                            }
                            for (const auto& frame : history.frames) if (frame.get() == selected) history.selected = frame;
                            history.frozen = true;
                        } else if (action == "capture") {
                            if (history.frames.empty()) {
                                return OpResult::Err("NO_FRAMES", "There is no finalized frame.");
                            }
                            history.selected = history.frames.back();
                            history.frozen = true;
                        } else if (action == "freeze") {
                            history.frozen = true;
                        } else if (action == "resume") {
                            history.frozen = false;
                        } else if (action == "clear") {
                            if (domain == "performance") {
                                StoreOf(context).ClearPerformance();
                            } else if (domain == "script") {
                                StoreOf(context).ClearScript();
                            } else {
                                StoreOf(context).ClearMemory();
                            }
                        }
                    }
                    OpData data = OpData::MakeObject(), frames = OpData::MakeArray();
                    for (const auto& frame : history.frames) {
                        OpData row = OpData::MakeObject();
                        row.Set("captureSessionId", Id(frame->captureSessionId));
                        row.Set("applicationFrameSerial", Id(frame->applicationFrameSerial));
                        row.Set("complete", OpData(frame->complete));
                        frames.Push(std::move(row));
                    }
                    data.Set("frames", std::move(frames));
                    data.Set("frozen", OpData(history.frozen));
                    data.Set("selectedSessionId", history.selected ? Id(history.selected->captureSessionId) : OpData{});
                    data.Set("selectedFrameSerial", history.selected ? Id(history.selected->applicationFrameSerial) : OpData{});
                    return OpResult::Data(std::move(data));
                };
                if (domain == "performance") {
                    return run(StoreOf(context).Performance());
                }
                if (domain == "script") {
                    return run(StoreOf(context).Script());
                }
                return run(StoreOf(context).Memory());
            };
            registry.Register(std::move(op));
        }
    }
    for (const bool script : {false, true}) {
        EditorOperator op;
        op.id = script ? "profiler.script.set_recording" : "profiler.performance.set_recording";
        op.label = script ? "Record Script Profiler" : "Record Performance Profiler";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        OpParam recording;
        recording.name = "recording";
        recording.type = OpParamType::Bool;
        op.params.push_back(recording);
        op.exec = [script](OpContext& context, const OpArgs& args) {
            if (!script && StoreOf(context).Benchmark().IsActive() && !args.GetBool("recording")) {
                return OpResult::Err("BENCHMARK_ACTIVE", "Cancel the benchmark before stopping Performance recording.");
            }
            if (script) {
                scene::ScriptProfiler::RequestRecording(args.GetBool("recording"));
            } else {
                profiler::Profiler::RequestRecording(args.GetBool("recording"));
            }
            return OpResult::Ok();
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.performance.set_capture_filter";
        op.label = "Set CPU Collection Filter";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        op.params.push_back(StringParam("category"));
        op.params.push_back(StringParam("scope"));
        op.exec = [](OpContext& context, const OpArgs& args) {
            if (StoreOf(context).Benchmark().IsActive()) {
                return OpResult::Err("BENCHMARK_ACTIVE", "Cancel the benchmark before changing its collection range.");
            }
            if (!profiler::Profiler::RequestCaptureFilter({args.GetString("category"), args.GetString("scope")})) {
                return OpResult::Err("BAD_ARG", "category is at most 128 bytes and scope at most 256 bytes.");
            }
            return OpResult::Data(CaptureFilter(profiler::Profiler::GetRequestedCaptureFilter()));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.benchmark.set_reference";
        op.label = "Use Benchmark As Comparison Reference";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        op.exec = [](OpContext& context, const OpArgs&) {
            if (!StoreOf(context).SetBenchmarkReference()) {
                return OpResult::Err("NOT_COMPLETE", "Complete a benchmark before retaining its comparison summary.");
            }
            return OpResult::Data(BenchmarkStatus(StoreOf(context)));
        };
        registry.Register(std::move(op));
    }
    for (const char* kind : {"performance", "script", "memory"}) {
        EditorOperator op;
        op.id = std::string("profiler.") + kind + ".snapshot";
        op.label = std::string(kind) + " Profiler Snapshot";
        op.category = "Profiler";
        op.kind = OpKind::Query;
        op.params.push_back(StringParam("captureSessionId"));
        op.params.push_back(StringParam("applicationFrameSerial"));
        OpParam limit;
        limit.name = "limit";
        limit.type = OpParamType::Int;
        limit.required = false;
        limit.defaultValue = 256;
        limit.hasRange = true;
        limit.minValue = 1;
        limit.maxValue = 8192;
        op.params.push_back(limit);
        const std::string domain = kind;
        if (domain == "script") {
            for (const char* filter : {"name", "type", "instance", "callback", "scene"}) {
                op.params.push_back(StringParam(filter));
            }
            op.params.push_back(StringParam("mode", {"edit", "play"}));
            op.params.push_back(StringParam("groupBy", {"type", "callback", "instance", "call_tree"}));
            op.params.push_back(StringParam("sort", {"self", "inclusive", "calls", "max_call", "name"}));
        }
        op.exec = [domain](OpContext& context, const OpArgs& args) { return domain == "script" ? ScriptQuery(StoreOf(context), args) : domain == "performance" ? PerformanceQuery(StoreOf(context), args)
                                                                                                                                                               : MemoryQuery(StoreOf(context), args); };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.benchmark.start";
        op.label = "Start Benchmark Capture";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        op.desc = "Capture completed application frames after warmup; start the C# workload separately at its READY boundary.";
        auto label = StringParam("label");
        label.required = true;
        op.params.push_back(std::move(label));
        for (const char* name : {"scenario", "camera", "configuration"}) {
            op.params.push_back(StringParam(name));
        }
        OpParam warmup;
        warmup.name = "warmupFrames";
        warmup.type = OpParamType::Int;
        warmup.required = false;
        warmup.defaultValue = 0;
        warmup.desc = "Number of completed frames to skip, at least zero.";
        op.params.push_back(std::move(warmup));
        OpParam frames;
        frames.name = "sampleFrames";
        frames.type = OpParamType::Int;
        frames.desc = "Number of completed frames to retain, greater than zero.";
        op.params.push_back(std::move(frames));
        op.exec = [](OpContext& context, const OpArgs& args) {
            const int warmup = args.GetInt("warmupFrames"), frames = args.GetInt("sampleFrames");
            const std::string label = args.GetString("label");
            if (label.empty() || warmup < 0 || frames <= 0) {
                return OpResult::Err("BAD_ARG", "label must be nonempty, warmupFrames nonnegative, and sampleFrames positive.");
            }
            if (StoreOf(context).Benchmark().IsActive() || StoreOf(context).PassiveCapture().IsActive()) {
                return OpResult::Err("BENCHMARK_ACTIVE", "A benchmark capture is already active.");
            }
            PerformanceBenchmarkConditions conditions{args.GetString("scenario"), args.GetString("camera"), args.GetString("configuration")};
            if (!StoreOf(context).StartBenchmark(label, static_cast<size_t>(warmup), static_cast<size_t>(frames), std::move(conditions))) {
                return OpResult::Err("BAD_ARG", "Warmup/sample count must be at most 60000; scenario/camera at most 256 bytes and configuration at most 1024 bytes.");
            }
            return OpResult::Data(BenchmarkStatus(StoreOf(context)));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.benchmark.status";
        op.label = "Benchmark Capture Status";
        op.category = "Profiler";
        op.kind = OpKind::Query;
        op.exec = [](OpContext& context, const OpArgs&) { return OpResult::Data(BenchmarkStatus(StoreOf(context))); };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.benchmark.result";
        op.label = "Benchmark Capture Result";
        op.category = "Profiler";
        op.kind = OpKind::Query;
        for (const char* name : {"offset", "count"}) {
            OpParam param;
            param.name = name;
            param.type = OpParamType::Int;
            param.required = false;
            param.defaultValue = std::string_view(name) == "offset" ? 0 : 256;
            op.params.push_back(std::move(param));
        }
        op.exec = [](OpContext& context, const OpArgs& args) { return BenchmarkResult(StoreOf(context), args); };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.benchmark.cancel";
        op.label = "Cancel Benchmark Capture";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        op.exec = [](OpContext& context, const OpArgs&) { StoreOf(context).CancelBenchmark(); return OpResult::Data(BenchmarkStatus(StoreOf(context))); };
        registry.Register(std::move(op));
    }

    {
        EditorOperator op;
        op.id = "profiler.frame_elapsed.start";
        op.label = "Start Passive Frame Elapsed Capture";
        op.category = "Profiler";
        op.kind = OpKind::Action;
        auto label = StringParam("label");
        label.required = true;
        op.params.push_back(std::move(label));
        for (const char* name : {"scenario", "camera", "configuration", "runtimeHash", "scenarioHash"}) {
            op.params.push_back(StringParam(name));
        }
        OpParam warmup;
        warmup.name = "warmupFrames";
        warmup.type = OpParamType::Int;
        warmup.required = false;
        warmup.defaultValue = 120;
        op.params.push_back(std::move(warmup));
        OpParam samples;
        samples.name = "sampleFrames";
        samples.type = OpParamType::Int;
        op.params.push_back(std::move(samples));
        op.exec = [](OpContext& context, const OpArgs& args) {
            const int warmup = args.GetInt("warmupFrames", 120), samples = args.GetInt("sampleFrames");
            const auto label = args.GetString("label");
            if (StoreOf(context).PassiveCapture().IsActive() || StoreOf(context).Benchmark().IsActive()) {
                return OpResult::Err("BENCHMARK_ACTIVE", "Cancel the existing capture before starting another mode.");
            }
            PassiveFrameElapsedConditions conditions{args.GetString("scenario"), args.GetString("camera"), args.GetString("configuration"), args.GetString("runtimeHash"), args.GetString("scenarioHash")};
            if (warmup < 0 || samples <= 0 || !StoreOf(context).PassiveCapture().CanStart(label, static_cast<size_t>(warmup), static_cast<size_t>(samples), conditions)) {
                return OpResult::Err("BAD_ARG", "Bounded counts/labels/conditions and optional 64-digit hex runtime/scenario hashes are required.");
            }
            if (!StoreOf(context).StartPassive(context.ctx, label, static_cast<size_t>(warmup), static_cast<size_t>(samples), std::move(conditions))) {
                return OpResult::Err("OFF_PLAY_REQUIRED", "Ordinary unpaused Play with Native effective/requested OFF and Script effective OFF is required; this action changes none of those states.");
            }
            return OpResult::Data(PassiveStatus(StoreOf(context)));
        };
        registry.Register(std::move(op));
    }
    for (const char* operation : {"status", "result", "cancel", "set_reference"}) {
        const std::string name = operation;
        EditorOperator op;
        op.id = "profiler.frame_elapsed." + name;
        op.label = "Passive Frame Elapsed " + name;
        op.category = "Profiler";
        op.kind = name == "status" || name == "result" ? OpKind::Query : OpKind::Action;
        if (name == "result") for (const char* field : {"offset", "count"}) {
            OpParam parameter;
            parameter.name = field;
            parameter.type = OpParamType::Int;
            parameter.required = false;
            parameter.defaultValue = std::string_view(field) == "offset" ? 0 : 256;
            op.params.push_back(std::move(parameter));
        }
        op.exec = [name](OpContext& context, const OpArgs& args) {
            if (name == "result") {
                return PassiveResult(StoreOf(context), args);
            }
            if (name == "cancel") {
                StoreOf(context).CancelPassive();
            }
            if (name == "set_reference" && !StoreOf(context).SetPassiveReference()) {
                return OpResult::Err("NOT_COMPLETE", "Complete a passive capture before retaining its reference summary.");
            }
            return OpResult::Data(PassiveStatus(StoreOf(context)));
        };
        registry.Register(std::move(op));
    }

}
}
