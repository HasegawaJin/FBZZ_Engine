/// @file    SequenceMoviePanel.cpp
/// @brief   シーンの再生時刻を固定し、パストレーシングした連番と MP4 を保存する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#include <Editor/Panels/Animation/SequenceMoviePanel.hpp>
#include <Editor/Panels/Animation/SequenceMovieClock.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Animation/Sequences/SequenceAsset.hpp>
#include <Engine/Core/Platform/DeveloperMode.hpp>
#include <Engine/Core/Scheduler/SystemContext.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Rendering/DebugViewSettings.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Scene/Components/Animation/SequencePlayerComponent.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Scene/Serialization/SceneSerializer.hpp>
#include <Engine/Scene/Systems/Animation/SequenceSystem.hpp>
#include <Engine/Scene/Systems/Transform/TransformSystem.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/RayTracing/RayTracingExtensionState.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Diagnostics/RenderDebugSnapshot.hpp>
#include "SequenceMovieEncoder.hpp"
#include <chrono>
#include <format>
#include <string_view>
#include <unordered_set>
#include <toml++/toml.hpp>

namespace fbzz::editor {
namespace {
namespace dir_util = util::dir_util;
namespace file_io = util::file_io;
namespace path_util = util::path_util;
constexpr uint32_t MOVIE_VIEW = renderer::RenderPlanSettings::SEQUENCE_MOVIE_VIEW;
constexpr uint32_t SAMPLE_BATCH = 4;
constexpr uint32_t MAX_STALLED_ATTEMPTS = 90;
constexpr int PREVIEW_SECONDS = 2;

bool IsMovieName(std::string_view name)
{
    return !name.empty() && name.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") == std::string_view::npos;
}

std::filesystem::path ResolveMovieAsset(const std::string& project, const char* input, const char* extension)
{
    const auto root = path_util::FromUtf8(project);
    std::error_code error;
    const auto assets = std::filesystem::weakly_canonical(asset::ProjectAssetsDirPath(root), error);
    if (error) {
        return {};
    }
    const auto path = std::filesystem::weakly_canonical(root / path_util::FromUtf8(input), error);
    const auto relative = path.lexically_relative(assets);
    if (error || relative.empty() || *relative.begin() == ".." || path.extension() != extension) {
        return {};
    }
    return path;
}

bool ResolveMovieCamera(scene::Scene& scene, const std::string& fixedCamera, float aspect,
    renderer::Camera& camera, fbzz::LayerMask& mask, std::string& cameraId)
{
    if (fixedCamera.empty()) {
        camera = scene::ResolveEditorGameCamera(scene, {}, aspect, &cameraId);
        mask = scene::ResolveGameCullingMask(scene);
        return !cameraId.empty();
    }

    auto* owner = scene.FindByGuid(fixedCamera);
    if (!owner || !owner->activeInHierarchy()) {
        return false;
    }
    const auto* component = owner->GetComponent<scene::CameraComponent>();
    if (!component || !component->enabled) {
        return false;
    }
    camera.m_position = owner->transform.worldPosition;
    camera.m_rotation = owner->transform.worldRotation;
    camera.m_fovY = component->fovY;
    camera.m_near = component->nearZ;
    camera.m_far = component->farZ;
    camera.m_aspect = aspect;
    camera.m_backgroundColor = component->backgroundColor;
    camera.m_clearMode = component->clearMode;
    mask = component->cullingMask;
    cameraId = fixedCamera;
    return true;
}
} // namespace

struct SequenceMoviePanel::Job {
    std::unique_ptr<scene::Scene> scene; ///< 保存済みの撮影シーンから読み込んだ独立のシーン。
    scene::SequencePlayerComponent* player = nullptr; ///< 撮影 Sequence のバインディングを持つプレイヤー。
    physics::World world; ///< SequenceSystem に渡す停止済みの物理ワールド。
    renderer::ResourceManager* resources = nullptr; ///< 描画先を作成した Editor のリソース管理器。
    renderer::ResourceHandle<renderer::RenderTargetTag> target; ///< 連番画像の読み戻し先。
    renderer::RenderSettings render; ///< 画素寸法を保つ撮影ビューの描画設定。
    scene::DebugViewSettings debugView; ///< 撮影ビューの診断表示。連番画像へ診断を焼き込まないよう、ゲーム画面と同じく切ってある。
    SequenceMovieClock clock; ///< シーケンス時刻と連番の進行を管理する時計。
    SequenceMovieEncoder encoder; ///< 一時 MP4 へのエンコードを所有する。
    std::filesystem::path directory; ///< 連番、設定、MP4 の出力先。
    std::string project; ///< 開始時のプロジェクトルート。切替時は撮影を中止する。
    std::string fixedCamera; ///< 全フレーム共通に指定したカメラ GUID。空なら自動選択。
    std::string cameraId; ///< 現在のフレームに描画したカメラ GUID。
    renderer::Camera camera; ///< 現在のフレーム中は変更しないカメラの姿勢と射影。
    fbzz::LayerMask mask = Layer::Everything; ///< 撮影カメラが描くレイヤー。
    bool evaluated = false; ///< 現在のフレームの姿勢を評価済みか。
    bool readbackPending = false; ///< 必要サンプル数に達し、描画提出後の読み戻しを待っているか。
    uint32_t stalled = 0; ///< サンプル数が増えなかった連続試行数。
    uint32_t width = 0; ///< 撮影先の幅 [px]。
    uint32_t height = 0; ///< 撮影先の高さ [px]。
    std::string frames = "frame,time_seconds,camera_id,x,y,z,samples\n"; ///< 再現性の確認用に保存する撮影履歴。
    std::string failure; ///< 描画提出後に処理する失敗の理由。空なら続行する。
    std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now(); ///< 書き出し実測の起点。
};

SequenceMoviePanel::SequenceMoviePanel()
{
    constexpr char DEFAULT_NAME[] = "SequenceMovie";
    std::copy(std::begin(DEFAULT_NAME), std::end(DEFAULT_NAME), m_name.begin());
}
SequenceMoviePanel::~SequenceMoviePanel() = default;

bool SequenceMoviePanel::StartFromSettings(EditorContext& ctx, const std::filesystem::path& path)
{
    std::string source;
    if (!file_io::ReadText(path, source)) {
        m_message = "Could not read the movie settings file.";
        return false;
    }
    const auto parsed = toml::parse(source);
    if (!parsed) {
        m_message = "Invalid movie settings TOML.";
        return false;
    }
    const auto copyText = [](auto& out, const std::string& value) {
        if (value.size() >= out.size() || value.find('\0') != std::string::npos) {
            return false;
        }
        std::copy(value.begin(), value.end(), out.begin());
        out[value.size()] = '\0';
        return true;
    };
    const auto& values = parsed.table();
    if (!copyText(m_scenePath, values["scene"].value_or(std::string{}))
        || !copyText(m_sequencePath, values["sequence"].value_or(std::string{}))
        || !copyText(m_camera, values["camera"].value_or(std::string{}))
        || !copyText(m_name, values["name"].value_or(path_util::ToUtf8(path.stem())))) {
        m_message = "A movie setting exceeds its text limit.";
        return false;
    }
    m_width = values["width"].value_or(0);
    m_height = values["height"].value_or(0);
    m_fps = values["fps"].value_or(0);
    m_firstFrame = values["firstFrame"].value_or(-1);
    m_frameCount = values["frameCount"].value_or(0);
    m_samples = values["samples"].value_or(0);
    return Start(ctx, values["preview"].value_or(false));
}

bool SequenceMoviePanel::Start(EditorContext& ctx, bool preview)
{
    if (m_job) {
        return false;
    }
    m_state = "failed";
    if (!ctx.renderer || !ctx.resources || ctx.projectRoot.empty()
        || (ctx.playMode && !ctx.playMode->IsInEditor())) {
        m_message = "Open a project in Edit mode.";
        return false;
    }
    const auto capabilities = ctx.renderer->GetCapabilities();
    if (!core::DeveloperMode::IsEnabled() || !capabilities.inlineRayQuery || !capabilities.bindless) {
        m_message = "Enable Developer Mode and use a device with DX12 inline ray queries.";
        return false;
    }
    if (m_width < 64 || m_height < 64 || m_width > 4096 || m_height > 4096
        || m_width % 2 || m_height % 2 || m_fps < 1 || m_fps > 120
        || m_firstFrame < 0 || m_frameCount < 1 || m_frameCount > 216000
        || m_samples < 1 || m_samples > 4096 || !IsMovieName(m_name.data())) {
        m_message = "Check resolution, frame range, FPS, samples and output name.";
        return false;
    }

    // 撮影シーンを独立して復元し、スクリプトや物理を起動せずに Sequence の姿勢だけを適用する。
    const auto scenePath = ResolveMovieAsset(ctx.projectRoot, m_scenePath.data(), ".scene");
    const auto sequencePath = ResolveMovieAsset(ctx.projectRoot, m_sequencePath.data(), ".sequence");
    std::string sceneText;
    std::string sequenceText;
    asset::SequenceAsset sequence;
    if (scenePath.empty() || sequencePath.empty() || !file_io::ReadText(scenePath, sceneText)
        || !file_io::ReadText(sequencePath, sequenceText) || !asset::LoadSequenceAssetFromToml(sequenceText, sequence)) {
        m_message = "Select a readable scene and Sequence under Assets.";
        return false;
    }
    auto job = std::make_unique<Job>();
    job->clock = {static_cast<uint32_t>(m_firstFrame),
        static_cast<uint32_t>(preview ? (std::min)(m_frameCount, m_fps * PREVIEW_SECONDS) : m_frameCount),
        static_cast<uint32_t>(m_fps), static_cast<uint32_t>(m_samples)};
    const double finalTime = (static_cast<double>(job->clock.firstFrame) + job->clock.frameCount - 1u) / job->clock.fps;
    if (finalTime > sequence.duration) {
        m_message = "The selected frame range exceeds the Sequence duration.";
        return false;
    }
    job->scene = scene::SceneSerializer::LoadPassiveDataFromText(sceneText, path_util::ToUtf8(scenePath));
    if (!job->scene) {
        m_message = "Could not load the capture scene.";
        return false;
    }
    for (const auto id : job->scene->GetEntities<scene::SequencePlayerComponent>()) {
        auto* player = job->scene->GetComponent<scene::SequencePlayerComponent>(id);
        auto* owner = job->scene->GetGameObject(id);
        if (!player || !player->enabled || !owner || !owner->activeInHierarchy()) {
            continue;
        }
        std::error_code error;
        const auto path = path_util::FromUtf8(asset::AssetManager::ResolveAssetPath(player->sequencePath));
        if (!std::filesystem::equivalent(sequencePath, path, error) || error) {
            continue;
        }
        if (job->player) {
            m_message = "The scene has multiple enabled players bound to this Sequence.";
            return false;
        }
        job->player = player;
    }
    if (!job->player) {
        m_message = "Bind the selected Sequence to an enabled Sequence Player in the scene.";
        return false;
    }
    job->player->authoringSequence = std::make_shared<const asset::SequenceAsset>(std::move(sequence));
    scene::SceneSerializer::ResolveMeshes(*job->scene, *ctx.resources);
    job->project = ctx.projectRoot;
    job->resources = ctx.resources;
    job->fixedCamera = m_camera.data();
    job->width = static_cast<uint32_t>(m_width);
    job->height = static_cast<uint32_t>(m_height);
    job->render = ctx.projectSettings.render;
    job->render.StripDebugVisualization();
    job->debugView = ctx.projectSettings.debugView.ForGameView();
    job->render.plan.viewMode = renderer::ViewMode::Lit;
    job->render.display.renderScale = 1.0f;
    job->render.modeRequest.mode = renderer::RenderMode::PATH_TRACING;
    job->render.modeRequest.pathProfile = renderer::PathTracingProfile::REFERENCE;
    job->render.graph.passOverrides.clear();

    // ジョブ別の保存先を作る。途中までの画像は確認でき、MP4 は完了後に公開する。
    const auto parent = path_util::FromUtf8(job->project) / "Library/Movies";
    job->directory = parent / path_util::FromUtf8(m_name.data());
    std::error_code error;
    if (!dir_util::EnsureDirectory(parent) || !std::filesystem::create_directory(job->directory, error)) {
        m_message = "Use a new output name under Library/Movies.";
        return false;
    }
    const auto settings = std::format(
        "scene = \"{}\"\nsequence = \"{}\"\ncamera = \"{}\"\nwidth = {}\nheight = {}\nfps = {}\nfirstFrame = {}\nframeCount = {}\nsamples = {}\n",
        scenePath.lexically_relative(path_util::FromUtf8(job->project)).generic_string(),
        sequencePath.lexically_relative(path_util::FromUtf8(job->project)).generic_string(),
        job->fixedCamera, job->width, job->height, job->clock.fps, job->clock.firstFrame,
        job->clock.frameCount, job->clock.samples);
    if (!file_io::WriteText(job->directory / "Settings.toml", settings)
        || !job->encoder.Open(job->directory / "Encoding.mp4", job->width, job->height, job->clock.fps)) {
        m_message = "Could not start the H.264 output.";
        job.reset();
        std::filesystem::remove(parent / m_name.data() / "Encoding.mp4", error);
        return false;
    }
    job->target = ctx.resources->RenderTargets().Create(job->width, job->height);
    m_output = path_util::ToUtf8(job->directory);
    m_saved = 0;
    m_total = job->clock.frameCount;
    m_committed = 0;
    m_seconds = 0.0;
    m_state = "rendering";
    m_message.clear();
    m_job = std::move(job);
    if (!m_job->target.IsValid()) {
        Finish("failed", "Could not allocate the frame render target.");
        return false;
    }
    return true;
}

void SequenceMoviePanel::RecordFrame(EditorContext& ctx)
{
    if (!m_job || m_job->readbackPending || !m_job->failure.empty()) {
        return;
    }
    auto& job = *m_job;
    if (ctx.projectRoot != job.project || ctx.resources != job.resources || !ctx.renderer
        || (ctx.playMode && !ctx.playMode->IsInEditor())) {
        Finish("cancelled", "The Editor left the capture project or Edit mode.");
        return;
    }
    auto& view = job.resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>().View(MOVIE_VIEW);
    // パストレーシングの履歴と診断は、RayTracing 拡張がビューの資源へ預けた状態から読む。
    // 書き出しは描画より先に履歴を読み書きするので、このビューの持ち主としてここで状態を登録する (登録済みなら何もしない)。
    renderer::RegisterRayTracingView(view);
    renderer::RegisterRayTracingShared(job.resources->Lifetime().AcquireOwnedSystem<renderer::CommonRenderResources>());
    auto& rayView = renderer::RayTracingView(view);
    if (!job.evaluated) {
        // 連番の時刻を 1 回だけ確定し、カットとシークを含むすべての境界で履歴を切る。
        job.player->editorScrubTime = static_cast<float>(job.clock.TimeSeconds());
        SystemContext system{*job.scene, job.world, job.resources, nullptr, 0.0f, 0.0f, false};
        // Scheduler を通らない単発評価でも、フレーム時間はホストとしてここで Time から写す。
        system.frameCount        = Time::frameCount;
        system.time              = Time::time;
        system.deltaTime         = Time::deltaTime;
        system.unscaledDeltaTime = Time::unscaledDeltaTime;
        scene::SequenceSystem sequence;
        sequence.Update(system);
        scene::FlushWorldTransforms(*job.scene);
        if (!ResolveMovieCamera(*job.scene, job.fixedCamera, static_cast<float>(job.width) / job.height,
            job.camera, job.mask, job.cameraId)) {
            Finish("failed", "No active camera at the selected Sequence time.");
            return;
        }
        rayView.path.history.Reset();
        job.evaluated = true;
        m_committed = 0;
    }

    const uint32_t previous = rayView.path.history.GetSampleCount();
    job.render.plan.sequenceMovieSamplesPerDispatch = (std::min)(SAMPLE_BATCH, job.clock.samples - previous);
    rayView.path.dispatchSucceeded = false;
    // 合成先を透明に戻し、前のバッチの出力や失敗した合成を保存時に判別できるようにする。
    ctx.renderer->SetRenderTarget(job.target, *job.resources);
    ctx.renderer->Clear({0, 0, 0, 0});
    scene::RenderSystem(*job.scene, *ctx.renderer, *job.resources, job.camera, { job.target, &job.render, job.mask },
                        { .debugView = &job.debugView });
    m_committed = rayView.path.history.GetSampleCount();
    if (rayView.path.dispatchSucceeded && m_committed > previous) {
        job.stalled = 0;
        job.readbackPending = job.clock.FrameReady(m_committed);
        return;
    }

    // アセットの読み込みを待つ。カバレッジ不足や dispatch 失敗が続く場合は Raster を保存せず終了する。
    if (++job.stalled < MAX_STALLED_ATTEMPTS) {
        return;
    }
    job.failure = "The Reference Path Tracer could not accumulate this view.";
    job.failure += " " + renderer::LastRenderDebugSnapshot().planDescription;
    const auto describeObject = [&job](const renderer::RayObjectId& id) -> std::string {
        if (id.sceneGeneration != job.scene->GetRenderSceneGeneration()) {
            return {};
        }
        const auto* object = job.scene->GetGameObject(scene::EntityID{id.index, id.generation});
        return object ? object->name : std::string{};
    };
    constexpr size_t MAX_DIAGNOSTICS = 12;
    std::unordered_set<std::string_view> reported;
    for (const auto& diagnostic : rayView.path.scene.diagnostics) {
        const std::string_view reason = renderer::DescribeRaySceneIssue(diagnostic.issue);
        if (reported.size() < MAX_DIAGNOSTICS && reported.insert(reason).second) {
            job.failure += std::format(" [{}: {}]", describeObject(diagnostic.objectId), reason);
        }
    }
    for (const auto& diagnostic : rayView.path.pathScene.diagnostics) {
        const std::string_view reason = renderer::DescribeRayPathSceneIssue(diagnostic.issue);
        if (reported.size() < MAX_DIAGNOSTICS && reported.insert(reason).second) {
            job.failure += std::format(" [{}: {}]", describeObject(diagnostic.objectId), reason);
        }
    }
}

void SequenceMoviePanel::CompleteFrame(EditorContext& ctx)
{
    if (!m_job) {
        return;
    }
    auto& job = *m_job;
    m_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - job.started).count();
    if (!job.failure.empty()) {
        const auto message = std::move(job.failure);
        Finish("failed", message.c_str());
        return;
    }
    if (!job.readbackPending) {
        return;
    }
    if (ctx.resources != job.resources || ctx.projectRoot != job.project || !ctx.renderer) {
        Finish("cancelled", "The Editor changed projects during frame readback.");
        return;
    }

    std::vector<uint8_t> pixels;
    uint32_t width = 0;
    uint32_t height = 0;
    const auto filename = std::format("Frame{:06d}.png", job.clock.savedFrames);
    if (!ctx.renderer->CaptureRenderTargetToPng(job.target, *job.resources, pixels, width, height)
        || width != job.width || height != job.height
        || !job.encoder.Append(pixels)
        || !file_io::WriteBinaryAtomic(job.directory / filename, pixels.data(), pixels.size())) {
        Finish("failed", "Frame readback, PNG write or H.264 encode failed.");
        return;
    }
    const auto position = job.camera.m_position;
    job.frames += std::format("{},{:.9f},{},{:.9f},{:.9f},{:.9f},{}\n",
        job.clock.savedFrames, job.clock.TimeSeconds(), job.cameraId, position.x, position.y, position.z, m_committed);
    job.clock.FrameSaved();
    m_saved = job.clock.savedFrames;
    job.readbackPending = false;
    job.evaluated = false;
    if (!job.clock.IsFinished()) {
        return;
    }
    if (!job.encoder.Finish() || !file_io::Rename(job.directory / "Encoding.mp4", job.directory / "Movie.mp4")) {
        Finish("failed", "Could not finalize the MP4.");
        return;
    }
    Finish("done", "Export complete.");
}

void SequenceMoviePanel::Finish(const char* state, const char* message)
{
    m_state = state;
    m_message = message;
    if (!m_job) {
        return;
    }
    auto& job = *m_job;
    m_seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - job.started).count();
    if (!file_io::WriteText(job.directory / "Frames.csv", job.frames)) {
        m_message += " Could not save the frame log.";
    }
    job.resources->Lifetime().AcquireOwnedSystem<renderer::RenderResources>().ReleaseView(MOVIE_VIEW);
    job.resources->Release(job.target);
    const auto temporary = job.directory / "Encoding.mp4";
    m_job.reset();
    std::error_code error;
    std::filesystem::remove(temporary, error);
}

void SequenceMoviePanel::OnShutdown()
{
    if (m_job) {
        Finish("cancelled", "The Editor closed.");
    }
}

void SequenceMoviePanel::OnRenderContent(EditorContext& ctx)
{
    ImGui::BeginDisabled(m_job != nullptr);
    ImGui::InputText(LOC("Scene"), m_scenePath.data(), m_scenePath.size());
    ImGui::InputText(LOC("Sequence"), m_sequencePath.data(), m_sequencePath.size());
    ImGui::InputTextWithHint("Camera", LOCT("Main camera / Sequence cuts"), m_camera.data(), m_camera.size());
    ImGui::InputText(LOC("Output name"), m_name.data(), m_name.size());
    ImGui::InputInt(LOC("Width"), &m_width);
    ImGui::InputInt(LOC("Height"), &m_height);
    ImGui::InputInt("FPS", &m_fps);
    ImGui::InputInt(LOC("First frame"), &m_firstFrame);
    ImGui::InputInt(LOC("Frame count"), &m_frameCount);
    ImGui::InputInt(LOC("Samples per pixel"), &m_samples);
    if (ImGui::Button(LOC("Preview (up to 2 s)"))) {
        Start(ctx, true);
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Export"))) {
        Start(ctx, false);
    }
    ImGui::EndDisabled();
    if (m_job && ImGui::Button(LOC("Cancel"))) {
        Finish("cancelled", "Export cancelled.");
    }
    if (m_total) {
        ImGui::ProgressBar(static_cast<float>(m_saved) / m_total);
        ImGui::Text(LOCT("%u / %u frames, %u samples, %.1f s"), m_saved, m_total, m_committed, m_seconds);
    }
    widgets::TextWrapped("%s", loc::RuntimeText(m_message.c_str()));
    widgets::TextWrapped("%s", m_output.c_str());
}

void SequenceMoviePanel::OnRegisterOperators(OperatorRegistry& registry)
{
    EditorOperator start;
    start.id = "sequence.movie.export";
    start.label = "Export Sequence Movie";
    start.category = "Animation";
    start.kind = OpKind::Action;
    start.desc = "Exports a PNG sequence and an MP4 from the saved scene and Sequence at a fixed time step.";
    for (const char* field : {"scene", "sequence", "camera", "name"}) {
        OpParam path;
        path.name = field;
        path.type = OpParamType::String;
        path.required = std::string_view(field) != "camera";
        start.params.push_back(std::move(path));
    }
    for (const char* field : {"width", "height", "fps", "firstFrame", "frameCount", "samples"}) {
        OpParam value;
        value.name = field;
        value.type = OpParamType::Int;
        start.params.push_back(std::move(value));
    }
    OpParam preview;
    preview.name = "preview";
    preview.type = OpParamType::Bool;
    preview.required = false;
    start.params.push_back(std::move(preview));
    start.exec = [this](OpContext& context, const OpArgs& args) {
        if (m_job) {
            return OpResult::Err("MOVIE_BUSY", "An export is already running.");
        }
        const auto copy = [&args](auto& buffer, const char* field) {
            const auto text = args.GetString(field);
            if (text.size() >= buffer.size()) {
                return false;
            }
            std::copy(text.begin(), text.end(), buffer.begin());
            buffer[text.size()] = '\0';
            return true;
        };
        if (!copy(m_scenePath, "scene") || !copy(m_sequencePath, "sequence")
            || !copy(m_camera, "camera") || !copy(m_name, "name")) {
            return OpResult::Err("BAD_PATH", "Scene, Sequence, camera or name exceeds the supported length.");
        }
        m_width = args.GetInt("width");
        m_height = args.GetInt("height");
        m_fps = args.GetInt("fps");
        m_firstFrame = args.GetInt("firstFrame");
        m_frameCount = args.GetInt("frameCount");
        m_samples = args.GetInt("samples");
        if (!Start(context.ctx, args.GetBool("preview"))) {
            return OpResult::Err("MOVIE_START_FAILED", m_message);
        }
        return OpResult::Ok();
    };
    registry.Register(std::move(start));

    EditorOperator status;
    status.id = "sequence.movie.status";
    status.label = "Sequence Movie Progress";
    status.category = "Animation";
    status.kind = OpKind::Query;
    status.exec = [this](OpContext&, const OpArgs&) {
        OpData data = OpData::MakeObject();
        data.Set("state", OpData(m_state));
        data.Set("message", OpData(m_message));
        data.Set("directory", OpData(m_output));
        data.Set("saved", OpData(static_cast<int>(m_saved)));
        data.Set("total", OpData(static_cast<int>(m_total)));
        data.Set("samples", OpData(static_cast<int>(m_committed)));
        data.Set("seconds", OpData(m_seconds));
        return OpResult::Data(std::move(data));
    };
    registry.Register(std::move(status));

    EditorOperator cancel;
    cancel.id = "sequence.movie.cancel";
    cancel.label = "Cancel Sequence Movie";
    cancel.category = "Animation";
    cancel.kind = OpKind::Action;
    cancel.exec = [this](OpContext&, const OpArgs&) {
        if (!m_job) {
            return OpResult::Err("NO_MOVIE_JOB", "There is no ongoing export.");
        }
        Finish("cancelled", "Export cancelled.");
        return OpResult::Ok();
    };
    registry.Register(std::move(cancel));
}
} // namespace fbzz::editor
