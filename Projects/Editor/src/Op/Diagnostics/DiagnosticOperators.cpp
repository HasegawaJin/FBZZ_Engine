/// @file    DiagnosticOperators.cpp
/// @brief   メモリ差分の基準と描画計画を画面なしで取得・保存する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/BuildPipeline/PackageBuildService.hpp>
#include <Editor/Project/StandaloneLauncher.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Diagnostics/Performance/MemoryLeakDiff.hpp>
#include <Graphics/RHI/Diagnostics/RenderDebugOverlay.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <charconv>
#include <filesystem>
namespace fbzz::editor {
void RegisterDiagnosticOperators(OperatorRegistry& registry)
{
    for (const bool launch : {false, true}) {
        EditorOperator op;
        op.id = launch ? "build.package_launch" : "build.package_reset";
        op.label = op.id;
        op.category = "Build";
        op.kind = OpKind::Action;
        op.desc = "Runs a completed game package, or clears the result of a stopped request. packageRequestId can specify the current request.";
        OpParam p;
        p.name = "packageRequestId";
        p.required = false;
        op.params.push_back(p);
        op.exec = [launch](OpContext& context, const OpArgs& args) {
            auto* service = context.ctx.packageBuild;
            if (!service) {
                return OpResult::Err("NO_PACKAGE_SERVICE", "The package build is not available.");
            }
            if (args.Has("packageRequestId") && args.GetString("packageRequestId") != service->RequestId()) {
                return OpResult::Err("PACKAGE_REQUEST_NOT_FOUND", "Specify the current request.");
            }
            if (service->IsRunning()) {
                return OpResult::Err("PACKAGE_RUNNING", "The package build is running.");
            }
            if (!launch) {
                service->Reset();
            } else {
                const auto& pipeline = service->Pipeline();
                const auto& exe = pipeline.GetOutputExePath();
                const auto status = service->Status();
                if (!status.Find("outputReady")->AsBool()) {
                    return OpResult::Err("NO_PACKAGE", "There is no runnable package.");
                }
                if (!StandaloneLauncher::LaunchExe(exe, "")) {
                    return OpResult::Err("LAUNCH_FAILED", "Cannot launch the packaged game.");
                }
            }
            auto data = service->Status();
            if (launch) {
                data.Set("launched", OpData(true));
            }
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
    {
        EditorOperator op;
        op.id = "profiler.memory.set_recording";
        op.label = op.id;
        op.kind = OpKind::Action;
        op.category = "Profiler";
        OpParam p;
        p.name = "recording";
        p.type = OpParamType::Bool;
        op.params.push_back(p);
        op.exec = [](OpContext& context, const OpArgs& args) { context.ctx.profilerHistory->SetMemoryRecording(args.GetBool("recording")); return OpResult::Ok(); };
        registry.Register(std::move(op));
    }
    for (const bool baseline : {false, true}) {
        EditorOperator op;
        op.id = baseline ? "profiler.memory.baseline" : "profiler.memory.diff";
        op.label = op.id;
        op.category = "Profiler";
        op.kind = baseline ? OpKind::Action : OpKind::Query;
        op.desc = "Returns the manual baseline, current diff, Play/Stop accumulation and pinned result of Renderer resources. Baseline capture/clear is reflected in the shared MemoryLeakDiff.";
        if (baseline) {
            OpParam p;
            p.name = "action";
            p.enumValues = {"capture", "clear"};
            op.params.push_back(p);
        }
        op.exec = [baseline](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            if (!ctx.memoryLeakDiff || !ctx.resources) {
                return OpResult::Err("NO_RESOURCES", "There is no resource ledger.");
            }
            auto& diff = *ctx.memoryLeakDiff;
            if (baseline) {
                if (args.GetString("action") == "capture") {
                    diff.CaptureBaseline(*ctx.resources, "Manual");
                } else {
                    diff.ClearBaseline();
                    diff.ClearSessionBaseline();
                }
            }
            const auto describe = [](const MemoryLeakReport& report) {
                OpData data = OpData::MakeObject(), rows = OpData::MakeArray(), released = OpData::MakeArray();
                const auto append = [](const auto& source, OpData& output) {
                    for (const auto& row : source) { OpData item = OpData::MakeObject(); item.Set("origin", OpData(row.origin)); item.Set("allocator", OpData(row.allocatorName));
                        item.Set("countDelta", OpData(static_cast<std::int64_t>(row.countDelta)));
                        item.Set("bytesDelta", OpData(static_cast<std::int64_t>(row.bytesDelta)));
                        output.Push(std::move(item)); }
                };
                append(report.rows, rows);
                append(report.shrunkRows, released);
                data.Set("rows", std::move(rows));
                data.Set("released", std::move(released));
                data.Set("valid", OpData(report.valid));
                data.Set("label", OpData(report.label));
                data.Set("countDelta", OpData(static_cast<std::int64_t>(report.totalCountDelta)));
                data.Set("bytesDelta", OpData(static_cast<std::int64_t>(report.totalBytesDelta)));
                data.Set("liveCount", OpData(static_cast<std::int64_t>(report.liveCount)));
                return data;
            };
            OpData data = OpData::MakeObject();
            data.Set("current", describe(diff.Compare(*ctx.resources)));
            data.Set("session", describe(diff.CompareSession(*ctx.resources)));
            data.Set("pinned", describe(diff.GetPinnedReport()));
            data.Set("cycleCount", OpData(diff.GetCycleCount()));
            data.Set("text", OpData(FormatMemoryReport(*ctx.resources, diff)));
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
    for (const bool save : {false, true}) {
        EditorOperator op;
        op.id = save ? "profiler.performance.save_render_plan" : "profiler.performance.render_plan";
        op.label = op.id;
        op.category = "Profiler";
        op.kind = save ? OpKind::Action : OpKind::Query;
        for (const char* key : {"captureSessionId", "applicationFrameSerial"}) {
            OpParam p;
            p.name = key;
            p.required = false;
            op.params.push_back(p);
        }
        if (save) {
            OpParam p;
            p.name = "name";
            p.required = false;
            op.params.push_back(p);
        }
        op.exec = [save](OpContext& context, const OpArgs& args) {
            std::string text = renderer::RenderDebugOverlay::GetLastSnapshot().planDescription;
            if (args.Has("captureSessionId") || args.Has("applicationFrameSerial")) {
                const auto sessionText = args.GetString("captureSessionId"), serialText = args.GetString("applicationFrameSerial");
                std::uint64_t session = 0, serial = 0;
                const auto first = std::from_chars(sessionText.data(), sessionText.data() + sessionText.size(), session);
                const auto second = std::from_chars(serialText.data(), serialText.data() + serialText.size(), serial);
                if (sessionText.empty() || serialText.empty() || first.ec != std::errc{} || second.ec != std::errc{} || first.ptr != sessionText.data() + sessionText.size() || second.ptr != serialText.data() + serialText.size()) {
                    return OpResult::Err("BAD_ARG", "Specify a session/serial pair.");
                }
                bool found = false;
                for (const auto& frame : context.ctx.profilerHistory->Performance().frames) {
                    if (frame->captureSessionId == session && frame->applicationFrameSerial == serial) {
                        text = frame->rendering.planDescription;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return OpResult::Err("FRAME_NOT_FOUND", "There are no retained frames.");
                }
            }
            if (text.empty()) {
                return OpResult::Err("NO_PLAN", "There is no render plan yet.");
            }
            OpData data = OpData::MakeObject();
            data.Set("text", OpData(text));
            if (save) {
                const auto name = args.GetString("name", "McpRenderPlan.txt");
                if (context.ctx.projectRoot.empty() || name.empty() || name.size() > 128 || name.find_first_of("/\\:*?\"<>|") != std::string::npos || name.find('\0') != std::string::npos
                    || util::path_util::FromUtf8(name).extension() != ".txt") {
                    return OpResult::Err("BAD_ARG", "name must be a .txt file name.");
                }
                const auto directory = util::path_util::FromUtf8(context.ctx.projectRoot) / "Artifacts/RenderGraph";
                const auto path = directory / util::path_util::FromUtf8(name);
                if (!util::dir_util::EnsureDirectory(directory) || !util::file_io::WriteTextAtomic(util::path_util::ToUtf8(path), text)) {
                    return OpResult::Err("SAVE_FAILED", "Cannot save the render plan.");
                }
                data.Set("path", OpData(util::path_util::ToUtf8(path)));
            }
            return OpResult::Data(std::move(data));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
