/// @file    AnimationPreviewOperators.cpp
/// @brief   アニメーションプレビューの対象・再生・解析・画像取得を直接APIへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include "../../Panels/AnimationPreview/AnimationPreviewInternal.hpp"
#include <Editor/Op/OperatorGroups.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Engine/Asset/AssetDatabase.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <algorithm>
#include <filesystem>
#include <memory>

namespace fbzz::editor {
void RegisterAnimationMaskPreviewOperators(OperatorRegistry& registry);

namespace {
using namespace animpreview;
struct PreviewJob {
    int id = 0; ///< ジョブの ID。
    std::string project; ///< プロジェクトルート。
    std::string filename; ///< 出力ファイル名。
    OpData result; ///< 応答に返す結果。
    bool finished = false; ///< 完了したか。
    bool rendered = false; ///< 描画を済ませたか。
    renderer::ResourceHandle<renderer::RenderTargetTag> target; ///< 描画先のレンダーターゲット。
};
struct PreviewJobs {
    int nextId = 1; ///< 次に発行するジョブ ID。
    std::vector<PreviewJob> jobs; ///< 実行中と完了済みのジョブ。
};
std::weak_ptr<PreviewJobs> activePreviewJobs;
std::string PreviewPath(EditorContext& ctx, const std::string& input)
{
    if (input.empty()) {
        return {};
    }
    std::string path = input.starts_with("guid:") ? asset::AssetDatabase::PathFromGuid(asset::AssetDatabase::GuidFromRef(input)) : input;
    auto absolute = util::path_util::FromUtf8(path);
    if (absolute.is_relative()) {
        absolute = util::path_util::FromUtf8(ctx.projectRoot) / absolute;
    }
    std::error_code error;
    if (!std::filesystem::is_regular_file(absolute, error)) {
        return {};
    }
    return util::path_util::ToUtf8(absolute);
}
const asset::AnimationClip* CurrentClip(AnimationPreviewContext& pv, const asset::Model*& model)
{
    model = pv.state.target.modelPath.empty() ? nullptr : asset::AssetManager::LoadAndGet<asset::Model>(pv.state.target.modelPath);
    return ResolveClip(model, pv.state.target.clipName, pv.state.target.animAssetPath);
}
OpData State(AnimationPreviewContext& pv)
{
    OpData data = OpData::MakeObject();
    const auto& target = pv.state.target;
    data.Set("mode", OpData(target.mode == PreviewTarget::Mode::None ? "none" : target.mode == PreviewTarget::Mode::Clip ? "clip" : "transition"));
    data.Set("model", OpData(target.modelPath));
    data.Set("clip", OpData(target.clipName));
    data.Set("animation", OpData(target.animAssetPath));
    data.Set("toClip", OpData(target.toClipName));
    data.Set("toSource", OpData(target.toSourcePath));
    data.Set("toAnimation", OpData(target.toAnimAssetPath));
    data.Set("blendSeconds", OpData(target.blendSeconds));
    data.Set("transitionStart", OpData(target.transitionStartSeconds));
    data.Set("time", OpData(pv.state.time));
    data.Set("duration", OpData(pv.state.timelineLength));
    data.Set("playing", OpData(pv.state.playing));
    data.Set("speed", OpData(pv.state.speed));
    data.Set("loop", OpData(pv.state.loop));
    data.Set("selectedBone", OpData(pv.state.selectedBoneNode));
    data.Set("cameraYaw", OpData(pv.state.yaw));
    data.Set("cameraPitch", OpData(pv.state.pitch));
    data.Set("cameraDistance", OpData(pv.state.distance));
    return data;
}
bool SelectClip(PreviewTarget& target, const std::string& name)
{
    if (name.empty()) {
        return true;
    }
    const auto* model = asset::AssetManager::LoadAndGet<asset::Model>(target.modelPath);
    if (!model) {
        return false;
    }
    for (const auto& clip : model->clips) {
        if (clip.name == name) {
            target.clipName = name;
            target.animAssetPath.clear();
            return true;
        }
    }
    return false;
}
} // namespace
namespace {
void FinishJob(PreviewJob& job, OpResult result)
{
    job.result = std::move(result.data);
    job.result.Set("job", OpData(job.id));
    job.result.Set("state", OpData(result.ok ? "done" : "failed"));
    if (!result.ok) {
        job.result.Set("errorCode", OpData(result.errorCode));
        job.result.Set("message", OpData(result.message));
    }
    job.finished = true;
}
} // namespace
void CompleteAnimationPreviewRequests(EditorContext& ctx)
{
    const auto jobs = activePreviewJobs.lock();
    if (!jobs) {
        return;
    }
    for (auto& job : jobs->jobs) {
        if (job.finished || !job.rendered) {
            continue;
        }
        const auto readback = [&]() -> OpResult {
            if (ctx.projectRoot != job.project) {
                return OpResult::Err("PROJECT_CHANGED", "The project changed after the request.");
            }
            if (!ctx.renderer || !ctx.resources) {
                return OpResult::Err("NO_RENDERER", "No render device is available.");
            }
            std::vector<uint8_t> png;
            uint32_t width = 0, height = 0;
            if (!ctx.renderer->CaptureRenderTargetToPng(job.target, *ctx.resources, png, width, height) || png.empty()) {
                return OpResult::Err("CAPTURE_FAILED", "Cannot read the image back.");
            }
            const auto directory = util::path_util::FromUtf8(job.project) / "Library/Captures";
            if (!util::dir_util::EnsureDirectory(directory) || !util::file_io::WriteBinaryAtomic(directory / util::path_util::FromUtf8(job.filename), png.data(), png.size())) {
                return OpResult::Err("CAPTURE_WRITE_FAILED", "Cannot save the PNG.");
            }
            OpData data = job.result;
            data.Set("path", OpData(util::path_util::ToUtf8(directory / util::path_util::FromUtf8(job.filename))));
            data.Set("width", OpData(width));
            data.Set("height", OpData(height));
            return OpResult::Data(std::move(data));
        };
        FinishJob(job, readback());
    }
}
void ProcessAnimationPreviewRequests(EditorContext& ctx)
{
    auto& pv = *ctx.animationPreview;
    const auto jobs = activePreviewJobs.lock();
    if (!jobs) {
        return;
    }
    for (auto& job : jobs->jobs) {
        if (job.finished || job.rendered) {
            continue;
        }
        if (ctx.projectRoot != job.project) {
            FinishJob(job, OpResult::Err("PROJECT_CHANGED", "The project changed after the request."));
            continue;
        }
        if (pv.state.target.mode == PreviewTarget::Mode::None) {
            FinishJob(job, OpResult::Err("NO_PREVIEW_TARGET", "There is no preview target."));
            continue;
        }
        pv.state.lastRenderFrame = -1;
        if (!RenderPreviewFrame(ctx, 1.0f)) {
            FinishJob(job, OpResult::Err("PREVIEW_RENDER_FAILED", "Cannot render the preview."));
            continue;
        }
        job.result = State(pv);
        job.result.Set("job", OpData(job.id));
        job.result.Set("state", OpData("reading"));
        job.target = pv.gpu.renderTarget;
        job.rendered = true;
        break;
    }
}
void RegisterAnimationPreviewOperators(OperatorRegistry& registry)
{
    using namespace animpreview;
    RegisterAnimationMaskPreviewOperators(registry);
    const auto jobs = std::make_shared<PreviewJobs>();
    activePreviewJobs = jobs;
    for (const char* action : {"inspect", "open", "control", "analyze", "capture", "status"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "animation.preview." + name;
        op.label = op.id;
        op.category = "Animation Preview";
        op.kind = name == "inspect" || name == "analyze" || name == "status" ? OpKind::Query : OpKind::Action;
        op.desc = "Operates the standalone Animation Preview without a screen. open specifies a transition with path/clip/model and optional toPath/toClip. Display settings are animation_preview in workspace.settings.configure. capture returns a job that saves the next rendered frame to Library/Captures; check completion with status.";
        if (name == "open") {
            for (const char* field : {"path", "clip", "model", "toPath", "toClip"}) {
                OpParam value;
                value.name = field;
                value.type = OpParamType::String;
                value.required = std::string(field) == "path";
                op.params.push_back(std::move(value));
            }
            for (const char* field : {"blendSeconds", "transitionStart"}) {
                OpParam value;
                value.name = field;
                value.type = OpParamType::Float;
                value.required = false;
                value.hasRange = true;
                value.minValue = 0;
                value.maxValue = 86400;
                op.params.push_back(std::move(value));
            }
        } else if (name == "control") {
            OpParam actionParam;
            actionParam.name = "action";
            actionParam.type = OpParamType::String;
            actionParam.enumValues = {"play", "pause", "stop", "seek", "step", "reset_camera", "focus_bone"};
            op.params.push_back(std::move(actionParam));
            for (const char* field : {"time", "step", "speed", "cameraYaw", "cameraPitch", "cameraDistance"}) {
                OpParam value;
                value.name = field;
                value.type = OpParamType::Float;
                value.required = false;
                value.hasRange = true;
                const std::string key = field;
                value.minValue = key == "step" || key == "cameraYaw" ? -86400.0f : key == "cameraPitch" ? -1.35f : key == "speed" ? 0.05f : key == "cameraDistance" ? 0.01f : 0.0f;
                value.maxValue = key == "speed" ? 4.0f : key == "cameraPitch" ? 1.35f : 86400.0f;
                op.params.push_back(std::move(value));
            }
            OpParam loop;
            loop.name = "loop";
            loop.type = OpParamType::Bool;
            loop.required = false;
            op.params.push_back(std::move(loop));
            OpParam bone;
            bone.name = "bone";
            bone.type = OpParamType::Int;
            bone.required = false;
            op.params.push_back(std::move(bone));
        } else if (name == "status") {
            OpParam job;
            job.name = "job";
            job.type = OpParamType::Int;
            op.params.push_back(std::move(job));
        } else if (name == "capture") {
            OpParam file;
            file.name = "name";
            file.type = OpParamType::String;
            file.required = false;
            op.params.push_back(std::move(file));
        }
        op.exec = [name, jobs](OpContext& context, const OpArgs& args) {
            auto& ctx = context.ctx;
            auto& pv = *ctx.animationPreview;
            if (name == "status") {
                for (const auto& job : jobs->jobs) {
                    if (job.id == args.GetInt("job")) {
                        return OpResult::Data(job.result);
                    }
                }
                return OpResult::Err("PREVIEW_JOB_NOT_FOUND", "No such capture job.");
            }
            if (name == "open") {
                const std::string path = PreviewPath(ctx, args.GetString("path"));
                PreviewTarget target;
                if (path.empty() || !ResolvePathTarget(pv, path, target)) {
                    return OpResult::Err("BAD_PATH", "Specify a previewable model or an .anim.");
                }
                if (args.Has("model")) {
                    const std::string model = PreviewPath(ctx, args.GetString("model"));
                    if (model.empty() || !LoadsAsPreviewableGeometry(model)) {
                        return OpResult::Err("BAD_MODEL", "Cannot read the geometry.");
                    }
                    target.modelPath = model;
                }
                if (!SelectClip(target, args.GetString("clip"))) {
                    return OpResult::Err("UNKNOWN_CLIP", "The model has no such clip.");
                }
                const auto* model = target.modelPath.empty() ? nullptr : asset::AssetManager::LoadAndGet<asset::Model>(target.modelPath);
                const auto* clip = ResolveClip(model, target.clipName, target.animAssetPath);
                if (!target.animAssetPath.empty() && !clip) {
                    return OpResult::Err("BAD_CLIP", "Cannot read the .anim.");
                }
                float duration = ClipDurationSeconds(clip, 1.0f);
                if (args.Has("toPath")) {
                    PreviewTarget to;
                    const std::string toPath = PreviewPath(ctx, args.GetString("toPath"));
                    if (toPath.empty() || !ResolvePathTarget(pv, toPath, to) || !SelectClip(to, args.GetString("toClip"))) {
                        return OpResult::Err("BAD_CLIP", "Cannot read the transition target.");
                    }
                    const auto* toModel = to.modelPath.empty() ? nullptr : asset::AssetManager::LoadAndGet<asset::Model>(to.modelPath);
                    if (!ResolveClip(toModel, to.clipName, to.animAssetPath)) {
                        return OpResult::Err("BAD_CLIP", "Cannot read the transition target clip.");
                    }
                    target.mode = PreviewTarget::Mode::Transition;
                    target.toClipName = to.clipName;
                    target.toSourcePath = to.modelPath;
                    target.toAnimAssetPath = to.animAssetPath;
                    target.blendSeconds = args.GetFloat("blendSeconds", 0.25f);
                    target.transitionStartSeconds = args.GetFloat("transitionStart", duration * 0.5f);
                    duration = std::max(duration, target.transitionStartSeconds + target.blendSeconds + 0.5f);
                }
                AdoptManualTarget(pv, target, !target.modelPath.empty());
                pv.state.timelineLength = duration;
                pv.state.debugPoseValid = false;
                pv.state.jointPositions.clear();
                pv.state.selectedBoneNode = -1;
            } else if (name != "inspect" && pv.state.target.mode == PreviewTarget::Mode::None) {
                return OpResult::Err("NO_PREVIEW_TARGET", "There is no preview target.");
            }
            if (name == "control") {
                const std::string action = args.GetString("action");
                if (args.Has("time") && args.GetFloat("time") > pv.state.timelineLength) {
                    return OpResult::Err("BAD_ARG", "time exceeds the end of the clip.");
                }
                const int bone = args.GetInt("bone", pv.state.selectedBoneNode);
                const asset::Model* model = nullptr;
                static_cast<void>(CurrentClip(pv, model));
                if (args.Has("bone") && (bone < -1 || !model || !model->skeleton || bone >= static_cast<int>(model->skeleton->nodes.size()))) {
                    return OpResult::Err("BAD_ARG", "bone is out of range.");
                }
                if (action == "focus_bone" && (bone < 0 || bone >= static_cast<int>(pv.state.jointPositions.size()))) {
                    return OpResult::Err("PREVIEW_NOT_READY", "Run capture first to obtain bone positions.");
                }
                if (args.Has("time")) {
                    pv.state.time = args.GetFloat("time");
                }
                if (args.Has("speed")) {
                    pv.state.speed = args.GetFloat("speed");
                }
                if (args.Has("loop")) {
                    pv.state.loop = args.GetBool("loop");
                }
                if (args.Has("cameraYaw")) {
                    pv.state.yaw = args.GetFloat("cameraYaw");
                }
                if (args.Has("cameraPitch")) {
                    pv.state.pitch = args.GetFloat("cameraPitch");
                }
                if (args.Has("cameraDistance")) {
                    pv.state.distance = std::max(0.01f, args.GetFloat("cameraDistance"));
                    pv.state.needsFraming = false;
                }
                if (args.Has("bone")) {
                    pv.state.selectedBoneNode = bone;
                }
                if (action == "play") {
                    pv.state.playing = true;
                } else if (action == "pause") {
                    pv.state.playing = false;
                } else if (action == "stop") {
                    pv.state.playing = false;
                    pv.state.time = 0;
                } else if (action == "seek") {
                    pv.state.playing = false;
                } else if (action == "step") {
                    pv.state.playing = false;
                    pv.state.time = std::clamp(pv.state.time + args.GetFloat("step", 1.0f / 30.0f), 0.0f, pv.state.timelineLength);
                } else if (action == "reset_camera") {
                    pv.state.needsFraming = true;
                    pv.state.yaw = 2.55f;
                    pv.state.pitch = 0.30f;
                } else if (action == "focus_bone") {
                    pv.state.pendingFocus = pv.state.jointPositions[static_cast<std::size_t>(bone)];
                    pv.state.hasPendingFocus = true;
                    pv.state.pendingDistance = std::max(0.1f, pv.state.boundsRadius * 0.5f);
                }
                pv.state.lastRenderFrame = -1;
            } else if (name == "analyze") {
                const asset::Model* model = nullptr;
                const auto* clip = CurrentClip(pv, model);
                if (!model || !model->skeleton || !clip) {
                    return OpResult::Err("NO_SKELETAL_CLIP", "A skeleton and a clip are required.");
                }
                AnimationTrackTable tracks;
                tracks.Update(*model->skeleton, clip, 0);
                RootMotionAnalysis analysis;
                AnalyzeRootMotion(*model->skeleton, *clip, tracks, analysis);
                OpData data = State(pv);
                OpData metrics = OpData::MakeObject();
                metrics.Set("valid", OpData(analysis.valid));
                metrics.Set("duration", OpData(analysis.duration));
                metrics.Set("pathLength", OpData(analysis.pathLength));
                metrics.Set("netDistance", OpData(analysis.netDistance));
                metrics.Set("averageSpeed", OpData(analysis.averageSpeed));
                metrics.Set("verticalRange", OpData(analysis.verticalRange));
                metrics.Set("loopPositionGap", OpData(analysis.loopPositionGap));
                metrics.Set("loopRotationGap", OpData(analysis.loopRotationGap));
                metrics.Set("loopWorstBone", OpData(analysis.loopWorstBone));
                metrics.Set("plantedSlide", OpData(analysis.plantedSlide));
                data.Set("analysis", std::move(metrics));
                return OpResult::Data(std::move(data));
            } else if (name == "capture") {
                if (!ctx.renderer || !ctx.resources || ctx.projectRoot.empty()) {
                    return OpResult::Err("NO_RENDERER", "No render device is available.");
                }
                const std::string filename = args.GetString("name", "AnimationPreview.png");
                if (filename.empty() || filename.size() > 128 || filename.find_first_of("/\\:*?\"<>|") != std::string::npos || util::path_util::FromUtf8(filename).extension() != ".png") {
                    return OpResult::Err("BAD_ARG", "name must be a PNG file name.");
                }
                for (const auto& pending : jobs->jobs) {
                    if (!pending.finished) {
                        return OpResult::Err("PREVIEW_CAPTURE_BUSY", "The previous capture is still pending.");
                    }
                }
                if (jobs->jobs.size() >= 32) {
                    jobs->jobs.erase(jobs->jobs.begin());
                }
                PreviewJob job;
                job.id = jobs->nextId++;
                job.project = ctx.projectRoot;
                job.filename = filename;
                job.result = OpData::MakeObject();
                job.result.Set("job", OpData(job.id));
                job.result.Set("state", OpData("queued"));
                OpData result = job.result;
                jobs->jobs.push_back(std::move(job));
                return OpResult::Data(std::move(result));
            }
            return OpResult::Data(State(pv));
        };
        registry.Register(std::move(op));
    }
}
} // namespace fbzz::editor
