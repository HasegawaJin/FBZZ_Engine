/// @file    StandaloneApp.cpp
/// @brief   スタンドアロンモードのゲームループ実装 (IModule)。
/// @author  Hasegawa Jin
/// @date    2026-05-31
///
/// @note IModule を継承して Application::Run() に乗せることで、Profiler::BeginFrame/EndFrame・MemorySystem・
/// @note Input::Update・PollEvents などのフレーム境界処理をエンジン側に統一する。
#include "StandaloneApp.hpp"
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Core/Timing/Time.hpp>
#include <Engine/Input/Input.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Editor/UI/Localization.hpp>
#include <Graphics/RHI/UI/IImGuiRenderer.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <imgui.h>
#include <chrono>
#include <ctime>

namespace fbzz::editor_launcher {


void StandaloneApp::FileLogSink::OnLog(const core::LogEntry& entry)
{
    if (!file.is_open()) {
        return;
    }
    const char* prefix = "";
    switch (entry.level) {
    case core::LogLevel::DEBUG:
        prefix = "[DEBUG] ";
        break;
    case core::LogLevel::INFO:
        prefix = "[INFO]  ";
        break;
    case core::LogLevel::WARNING:
        prefix = "[WARN]  ";
        break;
    case core::LogLevel::LOG_ERROR:
        prefix = "[ERROR] ";
        break;
    }
    file << prefix << entry.message << '\n';
    file.flush();
}

StandaloneApp::StandaloneApp(renderer::IRenderer& renderer,
                             renderer::IImGuiRenderer& imguiRenderer,
                             renderer::ResourceManager& resources,
                             const LaunchProject& project,
                             ProjectSettings& settings)
    : m_renderer(renderer)
    , m_imguiRenderer(imguiRenderer)
    , m_resources(resources)
    , m_project(project)
    , m_settings(settings)
{}

bool StandaloneApp::OnInit()
{
    // Standalone は WIN32 サブシステムのためコンソールがなく printf が見えない。OutputDebugString もデバッガが
    // デバッガがない場合にも game.log を exe 隣に生成し Debug・Release 両方でログを残す。
    const std::filesystem::path logPath =
        util::dir_util::GetExecutableDirectory() / L"game.log";
    m_logSink.file.open(logPath, std::ios::out | std::ios::trunc);
    if (m_logSink.file.is_open()) {
        // 起動時刻をヘッダとして書く
        const auto now = std::chrono::system_clock::now();
        const std::time_t t = std::chrono::system_clock::to_time_t(now);
        char timeBuf[64] = {};
        ctime_s(timeBuf, sizeof(timeBuf), &t);
        m_logSink.file << "=== FBZZ Standalone Log === " << timeBuf;
        core::Logger::AddSink(&m_logSink);
    }

    m_runtime.ApplySettings(m_settings);
    core::Application::Get().GetWindow().Startup().Report(L"Registering scenes", 0.50f);
    m_runtime.RegisterScenes(m_project.root, m_resources);
    m_runtime.LoadScene(m_project.sceneFile);
    auto& app = core::Application::Get();
    // StandaloneのProjectRuntimeにもApplication所有のAudioManagerを共有する。
    m_runtime.GetSceneManager().SetAudioManager(app.GetAudioManager());
    if (auto* audioManager = app.GetAudioManager()) {
        audioManager->SetVoiceLimit(static_cast<size_t>(m_settings.audio.voiceLimit));
        audioManager->ApplyBusLayout(m_settings.audio.BuildBusLayout());
    }
    // 起動時だけアセットを展開し、以後の graphics 設定は実行用コピーへ適用する。
    renderer::RenderSettings resolvedSettings;
    (void)asset::ResolveRenderPipelineSettings(m_settings.render,
        m_settings.renderPipelineAssetPath, resolvedSettings);
    m_settings.render = std::move(resolvedSettings);
    app.SetActiveRenderSettings(&m_settings.render);
    m_runtime.ActivateScriptRuntime(
        m_renderer, app.GetWindow().GetWidth(), app.GetWindow().GetHeight());
    m_settings.cursor.Apply(util::path_util::ToUtf8(m_project.root));
    core::Cursor::SetSuppressed(false);
    core::Cursor::ClearClipRegion();
    (void)core::Cursor::AcquireGameInput();

    // プロファイラオーバーレイ用 ImGui を初期化する。StandaloneApp は EditorApp を使わないため ImGui コンテキストが
    // Editor のコンテキストは存在しないため、Release でも独立したコンテキストを作成する。
    m_imguiCtx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    // ini を書かない (スタンドアロンゲームのドキュメントを汚さない)
    io.IniFilename = nullptr;
    m_imguiRenderer.ImGuiInit(core::Application::Get().GetWindow().GetHandle());
    app.GetWindow().Startup().Report(L"Loading " + m_project.sceneFile.filename().wstring(), 0.72f);

    return true;
}

void StandaloneApp::OnUpdate(float dt)
{
    if (input::Input::PhysicalKeyHeld(input::KeyCode::SHIFT) && input::Input::PhysicalKeyDown(input::KeyCode::F1)) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
    } else if (!core::Cursor::IsGameInputOwned() && core::Cursor::GetState().windowActive
             && input::Input::PhysicalMouseButtonDown(0)) {
        (void)core::Cursor::AcquireGameInput();
    }
    core::Cursor::ApplyLock();
    // F3 でプロファイラオーバーレイをトグルする
    if (input::Input::KeyDown(input::KeyCode::F3)) {
        m_showProfiler = !m_showProfiler;
    }

    m_runtime.Update(dt, m_settings, true);
    auto& app = core::Application::Get();
    auto& startup = app.GetWindow().Startup();
    if (startup.Pending()) {
        if (!m_runtime.GetActiveScene()) {
            const std::wstring reason = util::StringUtils::ToWide(LOCT("Could not load the start scene."));
            startup.Fail(reason + L"\n" + m_project.sceneFile.wstring());
            app.Quit();
            return;
        }
        startup.Report(L"Rendering first frame", 0.92f);
    }
}

void StandaloneApp::OnLateUpdate(float dt)
{
    m_runtime.LateUpdate(dt);
}

void StandaloneApp::OnRender()
{
    auto& app = core::Application::Get();

    {
        FBZZ_PROFILE_SCOPE("Renderer::BeginFrame");
        m_renderer.BeginFrame();
    }
    m_renderer.SetRenderTarget({}, m_resources);
    m_renderer.Clear({ 0.02f, 0.02f, 0.05f, 1.0f });

    const auto [w, h] = std::make_pair(app.GetWindow().GetWidth(), app.GetWindow().GetHeight());
    m_runtime.UpdateScriptViewport(w, h);
    const float aspect = (h > 0) ? (static_cast<float>(w) / static_cast<float>(h)) : 1.0f;

    // LoadScene によるシーン遷移後は SceneManager が新しい Scene を所有するため、ProjectRuntime の Active Scene を
    // 遷移前 Scene を保持せず ProjectRuntime の Active Scene を参照する。
    scene::Scene* activeScene = m_runtime.GetActiveScene();
    if (!activeScene) {
        {
            FBZZ_PROFILE_SCOPE("Renderer::EndFrame");
            m_renderer.EndFrame();
        }
        return;
    }
    const renderer::Camera gameCamera = scene::ResolveGameCamera(*activeScene, aspect);

    scene::RenderSystemUIOptions uiOptions{};
    uiOptions.enabled            = true;
    uiOptions.gameplayInput      = true;
    uiOptions.viewportWidth      = static_cast<float>(w);
    uiOptions.viewportHeight     = static_cast<float>(h);
    uiOptions.mouseInCanvasSpace = input::Input::MousePosition();
    uiOptions.mousePressed       = input::Input::MouseButton(0);
    uiOptions.targetView         = scene::UIRenderTargetView::GameViewport;
    uiOptions.context            = &m_runtime.GetGameUIContext();
    scene::RenderSystem(*activeScene, m_renderer, m_resources, gameCamera, { {}, &m_settings.render, fbzz::Layer::Everything },
                        { .ui = &uiOptions, .debugView = &m_settings.debugView });

    // プロファイラオーバーレイ (F3 で表示)
    m_imguiRenderer.ImGuiNewFrame();
    ImGui::NewFrame();

    if (m_showProfiler) {
        const float dt = Time::deltaTime;
        const float fps = (dt > 0.0f) ? (1.0f / dt) : 0.0f;

        ImGui::SetNextWindowPos({ 8.0f, 8.0f }, ImGuiCond_Always);
        ImGui::SetNextWindowSize({ 360.0f, 0.0f }, ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.75f);
        ImGui::Begin("##ProfOverlay", nullptr,
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
            ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

        ImGui::Text("FPS: %.1f  (%.2f ms)", fps, dt * 1000.0f);
        ImGui::Separator();

        const auto& records = profiler::Profiler::GetLastFrameRecords();
        double totalMs = 0.0;
        for (const auto& r : records) {
            totalMs += r.elapsedMs;
        }
        ImGui::Text("Total: %.3f ms", totalMs);
        ImGui::Spacing();

        // カテゴリ別集計
        struct CatSum {
            const char* name;
            double ms;
        };
        CatSum cats[] = {
            { "Input",   0.0 }, { "Scene",  0.0 }, { "Physics", 0.0 },
            { "Render",  0.0 }, { "Memory", 0.0 }, { "Other",   0.0 },
        };
        for (const auto& r : records) {
            auto add = [&](int idx) { cats[idx].ms += r.elapsedMs; };
            std::string_view n = r.name;
            if (n.find("Input") != std::string_view::npos) {
                add(0);
            } else if (n.find("Script") != std::string_view::npos ||
                     n.find("Transform") != std::string_view::npos ||
                     n.find("Animator") != std::string_view::npos) {
                add(1);
            } else if (n.find("Physics") != std::string_view::npos) {
                add(2);
            } else if (n.find("Render") != std::string_view::npos ||
                     n.find("Renderer") != std::string_view::npos) {
                add(3);
            } else if (n.find("Memory") != std::string_view::npos) {
                add(4);
            } else {
                add(5);
            }
        }
        for (const auto& c : cats) {
            if (c.ms > 0.0) {
                ImGui::Text("  %-10s %.3f ms", c.name, c.ms);
            }
        }

        ImGui::End();
    }

    ImGui::Render();
    m_imguiRenderer.ImGuiRenderDrawData();

    {
        FBZZ_PROFILE_SCOPE("Renderer::EndFrame");
        m_renderer.EndFrame();
    }
}

void StandaloneApp::OnShutdown()
{
    m_runtime.Shutdown();
    core::Cursor::ResetForEditor();
    core::Application::Get().SetActiveRenderSettings(nullptr);

    if (m_imguiCtx) {
        m_imguiRenderer.ImGuiShutdown();
        ImGui::DestroyContext(m_imguiCtx);
        m_imguiCtx = nullptr;
    }

    core::Logger::RemoveSink(&m_logSink);
}

} // namespace fbzz::editor_launcher
