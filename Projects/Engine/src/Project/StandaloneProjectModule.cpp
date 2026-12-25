/// @file    StandaloneProjectModule.cpp
/// @brief   Standaloneプロジェクト共通のゲーム更新・描画モジュール実装。
/// @author  Hasegawa Jin
/// @date    2026-06-22
#include <Engine/Project/StandaloneProjectModule.hpp>
#include <Engine/Project/RuntimeWarmup.hpp>
#include "../Rendering/Extraction/StandaloneShaders.hpp"
#include "../Scene/Prefab/PrefabWarmup.hpp"
#include <Engine/Asset/RenderSettings/RenderPipelineAsset.hpp>

#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Application.hpp>
#include <Engine/Core/Platform/Cursor.hpp>
#include <Engine/Input/Input.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedGamePackage.hpp>
#include <Engine/Scene/Managed/Runtime/ManagedScriptRuntime.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Util/DirectoryUtil.hpp>
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Scene/Hierarchy/SceneUtils.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Rendering/Extension/RayTracingExtensionSet.hpp>
#include <Physics/Collision/Filtering/Layer.hpp>

#include <toml++/toml.hpp>
#include <optional>
#include <string_view>
#include <utility>

namespace fbzz::scene {

namespace {

/// @brief 描画と同じプロジェクト相対キーだけを許可する。
bool IsProjectAssetPath(std::string_view path, std::string_view extension)
{
    if (!path.starts_with("Assets/") || !path.ends_with(extension)) {
        return false;
    }
    return path.find_first_of(":\\") == std::string_view::npos && path.find('\0') == std::string_view::npos
        && path.find("/../") == std::string_view::npos && path.find("/./") == std::string_view::npos
        && path.find("//") == std::string_view::npos;
}

/// @brief 個別の読み込み失敗は起動を止めず、通常の描画時に再試行する。
void WarmProjectShader(renderer::ResourceManager& resources, const std::string& path)
{
    if (!IsProjectAssetPath(path, ".hlsl")) {
        FBZZ_LOG_WARN("Ignoring invalid shader warmup path: %s", path.c_str());
        return;
    }
    // Editor 内の再生では、終わったときに解放させる。それ以外では Load と同じく残る。
    if (!resources.Shaders().LoadForScene(path).IsValid()) {
        FBZZ_LOG_WARN("Shader warmup failed, retrying on demand: %s", path.c_str());
    }
}

/// @brief 任意の起動設定で選んだプレハブだけを先読みする。
void WarmProjectPrefabs(renderer::ResourceManager& resources, const toml::array& prefabs)
{
    for (const auto& node : prefabs) {
        const auto path = node.value_or(std::string{});
        if (IsProjectAssetPath(path, ".prefab")) {
            prefab_detail::WarmPrefabResources(resources, path);
        }
    }
}

/// @brief 先読みの設定を読む。
/// @return 設定が無いか、読めなければ空。読めなかった理由は警告に残す。
std::optional<toml::table> ReadRuntimeWarmup(const std::filesystem::path& manifest)
{
    if (!util::file_io::Exists(manifest)) {
        return std::nullopt;
    }
    std::string text;
    if (!util::file_io::ReadText(manifest, text)) {
        FBZZ_LOG_WARN("Could not read shader warmup settings: %s", util::path_util::ToUtf8(manifest).c_str());
        return std::nullopt;
    }
    auto parsed = toml::parse(text);
    if (!parsed) {
        FBZZ_LOG_WARN("Invalid shader warmup settings: %s", util::path_util::ToUtf8(manifest).c_str());
        return std::nullopt;
    }
    return std::move(parsed).table();
}

/// @brief 設定が挙げるプレハブとシェーダーを読み込む。
void WarmListedAssets(renderer::ResourceManager& resources, const toml::table& settings)
{
    if (const auto* prefabs = settings["prefabs"].as_array()) {
        WarmProjectPrefabs(resources, *prefabs);
    }
    const auto* shaders = settings["shaders"].as_array();
    if (!shaders) {
        return;
    }
    for (const auto& node : *shaders) {
        WarmProjectShader(resources, node.value_or(std::string{}));
    }
}

} // namespace

void PrepareStandaloneShaders(renderer::ResourceManager& resources, const std::filesystem::path& manifest)
{
    ReleaseStandaloneShaders(resources);
    FBZZ_PROFILE_SCOPE("Standalone::PrepareShaders");
    const auto settings = ReadRuntimeWarmup(manifest);
    if (!settings) {
        return;
    }
    if ((*settings)["static_shader_metadata"].value_or(false)) {
        render_extraction_detail::EnableStaticShaderMetadata(resources);
    }
    WarmListedAssets(resources, *settings);
}

void WarmRuntimeAssets(renderer::ResourceManager& resources, const std::filesystem::path& manifest)
{
    FBZZ_PROFILE_SCOPE("Runtime::WarmAssets");
    const auto settings = ReadRuntimeWarmup(manifest);
    if (settings) {
        WarmListedAssets(resources, *settings);
    }
}

StandaloneProjectModule::StandaloneProjectModule(renderer::IRenderer& renderer,
                                                 renderer::ResourceManager& resources,
                                                 std::filesystem::path projectRoot,
                                                 std::filesystem::path startSceneFile,
                                                 ProjectSettings& settings)
    : m_renderer(renderer)
    , m_resources(resources)
    , m_projectRoot(std::move(projectRoot))
    , m_startSceneFile(std::move(startSceneFile))
    , m_settings(settings)
{
}

StandaloneProjectModule::StandaloneProjectModule(renderer::IRenderer& renderer,
                                                 renderer::ResourceManager& resources,
                                                 std::filesystem::path projectRoot,
                                                 std::filesystem::path startSceneFile,
                                                 ProjectSettings& settings,
                                                 bool exactStartScene)
    : StandaloneProjectModule(renderer, resources, std::move(projectRoot), std::move(startSceneFile), settings)
{
    m_exactStartScene = exactStartScene;
}

bool StandaloneProjectModule::OnInit()
{
    m_startup.BeginInit();
    auto& startup = core::Application::Get().GetWindow().Startup();
    startup.Report(L"Starting C# runtime", 0.42f);

    // 開発保留中の RayTracing は拡張として登録する。登録しなければ RT は一切走らない (実際の使用は開発者モードが別に許可する)。
    RegisterRayTracingRenderExtensions();
    std::string diagnostic;
    // C# ホストは常に実行ファイル基準。ゲーム DLL は配布時の manifest または開発用世代から決める。
    const auto hostDirectory = util::dir_util::GetExecutableDirectory() / L"Managed";
    if (!InitializeManagedGame(m_projectRoot, hostDirectory, FBZZ_CMAKE_CONFIG, m_managedLoaded, diagnostic)) {
        FBZZ_LOG_ERROR("Standalone C# startup failed: %s", diagnostic.c_str());
        startup.Fail(L"C# initialization failed.\n" + util::StringUtils::ToWide(diagnostic));
        return false;
    }
    m_runtime.ApplySettings(m_settings);
    startup.Report(L"Preparing shaders", 0.55f);
    PrepareStandaloneShaders(m_resources, m_projectRoot / RUNTIME_WARMUP_FILE);
    m_runtime.RegisterScenes(m_projectRoot, m_resources);
    if (m_exactStartScene) {
        // 同じ拡張子なしファイル名のシーンが複数ある場合も、選択された正確なパスを優先するため最後に登録する。
        const std::string name = util::path_util::ToUtf8(m_startSceneFile.stem());
        m_runtime.GetSceneManager().RegisterFromFile(name, util::path_util::ToUtf8(m_startSceneFile), m_resources);
    }
    m_runtime.LoadScene(m_startSceneFile);
    auto& app = core::Application::Get();
    // GameHubを経由しない各プロジェクトのStandaloneでもScene Audioを有効にする。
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
    // カーソルの拘束と表示はスクリプトが名乗る (cursor.Push)。設定が持つのは «絵» だけ。
    m_settings.cursor.Apply(util::path_util::ToUtf8(m_projectRoot));
    m_runtime.ActivateScriptRuntime(
        m_renderer, app.GetWindow().GetWidth(), app.GetWindow().GetHeight());
    core::Cursor::SetSuppressed(false);
    core::Cursor::ClearClipRegion();
    (void)core::Cursor::AcquireGameInput();
    // 実際のファイル読み込みは最初の Update で行う。配布版もそこで成否を確認する。
    // 確認の前に起動画面を閉じた場合は、初期化を終えているので失敗にしない。
    startup.Report(L"Loading " + m_startSceneFile.filename().wstring(), 0.72f);
    m_startup.FinishInit();
    return true;
}

void StandaloneProjectModule::OnUpdate(float dt)
{
    // Locked は中央へ戻す処理そのものがここにあり、Confined も他アプリが ClipCursor を
    // Confined は他アプリの ClipCursor で外れるため毎フレーム張り直す。
    // Input::Update の直後・スクリプトの前に解くことで Locked の移動量を当該フレームで読める。
    if (input::Input::PhysicalKeyHeld(input::KeyCode::SHIFT) && input::Input::PhysicalKeyDown(input::KeyCode::F1)) {
        core::Cursor::ReleaseGameInput(core::CursorSuspendReason::RELEASED);
    }
    else if (!core::Cursor::IsGameInputOwned() && core::Cursor::GetState().windowActive
             && input::Input::PhysicalMouseButtonDown(0))
        (void)core::Cursor::AcquireGameInput();
    core::Cursor::ApplyLock();
    const auto& window = core::Application::Get().GetWindow();
    m_runtime.UpdateScriptViewport(window.GetWidth(), window.GetHeight());
    m_runtime.Update(dt, m_settings, true);
    if (m_startup.WaitingForStartScene()) {
        const bool loaded = m_runtime.GetActiveScene() != nullptr;
        m_startup.ResolveStartScene(loaded);
        if (!loaded) {
            FBZZ_LOG_ERROR("Standalone could not load its selected scene.");
            core::Application::Get().GetWindow().Startup().Fail(
                L"Could not load the start scene.\n" + m_startSceneFile.wstring());
            core::Application::Get().Quit();
            return;
        }
        core::Application::Get().GetWindow().Startup().Report(L"Rendering first frame", 0.92f);
    }
}

void StandaloneProjectModule::OnLateUpdate(float dt)
{
    m_runtime.LateUpdate(dt);
}

void StandaloneProjectModule::OnRender()
{
    auto& app = core::Application::Get();

    {
        FBZZ_PROFILE_SCOPE("Renderer::BeginFrame");
        m_renderer.BeginFrame();
    }
    m_renderer.SetRenderTarget(renderer::ResourceHandle<renderer::RenderTargetTag>{}, m_resources);
    m_renderer.Clear({ 0.02f, 0.02f, 0.05f, 1.0f });

    const uint32_t width = app.GetWindow().GetWidth();
    const uint32_t height = app.GetWindow().GetHeight();
    m_runtime.UpdateScriptViewport(width, height);
    const float aspect = height > 0
        ? static_cast<float>(width) / static_cast<float>(height)
        : 1.0f;

    Scene* activeScene = m_runtime.GetActiveScene();
    if (!activeScene) {
        FBZZ_PROFILE_SCOPE("Renderer::EndFrame");
        m_renderer.EndFrame();
        return;
    }

    const renderer::Camera gameCamera = ResolveGameCamera(*activeScene, aspect);
    RenderSystemUIOptions uiOptions{};
    uiOptions.enabled = true;
    uiOptions.gameplayInput = true;
    uiOptions.viewportWidth = static_cast<float>(width);
    uiOptions.viewportHeight = static_cast<float>(height);
    uiOptions.mouseInCanvasSpace = input::Input::MousePosition();
    uiOptions.mousePressed = input::Input::MouseButton(0);
    uiOptions.targetView = UIRenderTargetView::GameViewport;
    uiOptions.context = &m_runtime.GetGameUIContext();

    RenderSystem(*activeScene, m_renderer, m_resources, gameCamera, { {}, &m_settings.render, Layer::Everything },
                 { .ui = &uiOptions, .debugView = &m_settings.debugView });
    {
        FBZZ_PROFILE_SCOPE("Renderer::EndFrame");
        m_renderer.EndFrame();
    }
}

void StandaloneProjectModule::OnShutdown()
{
    ReleaseStandaloneShaders(m_resources);
    // PhysicsProxy が破棄済み World を参照しないよう、managed runtime を止める前に scene context を解除する。
    m_runtime.Shutdown();
    if (m_managedLoaded) {
        ManagedScriptRuntime::Instance().Unload();
        ManagedScriptRuntime::Instance().Shutdown();
        m_managedLoaded = false;
    }
    core::Application::Get().SetActiveRenderSettings(nullptr);
    core::Cursor::ResetForEditor();
}

}
