/// @file    Application.cpp
/// @brief   Application シングルトンの初期化とメインループ。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Window / Renderer / Audio / SceneManager を所有し、エンジン全体の寿命を管理する。
/// @note sandbox 側で手動ループする場合も、初期化済みサブシステムの入口になる。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <timeapi.h>
#include "Engine/Application.hpp"
#include <Engine/Project/SplashHandoff.hpp>
#include "Engine/Asset/Streaming/AssetStreaming.hpp"
#include "Engine/Asset/Streaming/StreamedTextureResolver.hpp"
#include "Engine/Core/Concurrency/TaskSystem.hpp"
#include "Engine/Core/Platform/Cursor.hpp"
#include "Engine/Core/Platform/IModule.hpp"
#include <Core/Logger/Logger.hpp>
#include <Core/Util/PackageUserData.hpp>
#include "Engine/Core/Timing/Time.hpp"
#include "Engine/Audio/AudioManager.hpp"
#include "Engine/Audio/Device/XAudio2Device.hpp"
#include "Engine/Input/Input.hpp"
#include "Engine/Input/InputActionMap.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Core/Profiler/Profiler.hpp>
#include <Engine/Profiler/ProfilerFrame.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <ApplicationFrameElapsedObserver.hpp>
#include "Graphics/RHI/Resources/ResourceManager.hpp"
#include "Graphics/RHI/RendererFactory.hpp"
#include <Graphics/RHI/Shaders/ShaderPathResolver.hpp>
#include <Engine/Util/Files/EngineAssetPath.hpp>
#include "Engine/Util/Files/SaveStore.hpp"
#include <Engine/Asset/AssetDatabase.hpp>
#include <Core/Util/PathUtil.hpp>
#include <string>
#include "Math/Scalar/MathContract.hpp"

namespace fbzz::core {

namespace {

/// @note Present の OS 送信メッセージを待ち合わせ中にも処理し、通常の入力キューは次の PollEvents へ残す。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-peekmessagew PM_QS_SENDMESSAGE.
void PumpRenderWaitMessages()
{
    if (Window::PollLoadingEvents()) {
        return;
    }
    MSG message{};
    (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
}

/// @brief 描画バックエンドを選ぶ。優先順位はコマンドライン (--renderer=) > 呼び出し側指定。
/// @note  DirectX 11 サポートは v1.0 で終了した (Docs/design/dx11-removal.md)。
/// @note --renderer=dx11 は起動を止めず DX12 へ倒すが、黙って倒すと設定が効いていると
/// @note 誤解されるため名指しで警告する。
renderer::RendererBackend SelectRendererBackend(renderer::RendererBackend fallback)
{
    const wchar_t* commandLine = GetCommandLineW();
    if (commandLine) {
        if (wcsstr(commandLine, L"--renderer=dx12")) {
            return renderer::RendererBackend::DX12;
        }
        if (wcsstr(commandLine, L"--renderer=dx11")) {
            FBZZ_LOG_WARN("Application: --renderer=dx11 is no longer supported as of v1.0. "
                          "Starting with DirectX 12 (Docs/design/dx11-removal.md).");
            return renderer::RendererBackend::DX12;
        }
    }
    return fallback;
}

/// @brief 利用者に見せる描画バックエンドの名前。ウィンドウタイトルと起動画面で共有する。
/// @note  バックエンドが 1 つになった後も残すのは、実行中のバイナリがどの API で
/// @note 動いているかをスクリーンショットだけで判別できるようにするため。
std::wstring BackendDisplayName(renderer::RendererBackend backend)
{
    switch (backend) {
    case renderer::RendererBackend::DX12:
        return L"DirectX 12";
    }
    return L"Unknown Renderer";
}

} // namespace

Application& Application::Get() {
    static Application instance;
    return instance;
}

/// @note 既定パスを Application が決めるのは、ゲーム側が設定し忘れてもセーブと設定が
/// @note 同じファイルへ落ちない状態を最初から保証するため。ゲームは SetPath / SetSlot で
/// @note 好きな場所へ差し替えてよい。
Application::Application()
    : m_saveStore(std::make_unique<util::SaveStore>("Saves/save0.toml"))
    , m_configStore(std::make_unique<util::SaveStore>("Config/settings.toml"))
{
}

Application::~Application() = default;

void Application::SetResourceManager(renderer::ResourceManager* resources)
{
    m_resourceOwner = resources ? resources->GetInstanceId() : 0;
    if (m_sceneManager) {
        m_sceneManager->SetResourceManager(resources);
    }
}

renderer::ResourceManager* Application::GetResourceManager() const
{
    return renderer::ResourceLifetime::FindOwner(m_resourceOwner);
}

bool Application::Init() {
    // エディタは常にデフォルト設定 (1920x1080 ウィンドウ) で起動する。
    // Standalone モードのみ ProjectSettings から取得した Config を渡す。
    return Init(Window::Config{});
}

bool Application::Init(const Window::Config& windowConfig,
                       renderer::RendererBackend preferredBackend) {
    profiler::frame_timeline::InitializeFromEnvironment();
    FBZZ_LOG_INFO("Application::Init: begin (preferred=%s)", renderer::ToString(preferredBackend));
    timeBeginPeriod(1);
    renderer::SetShaderPathResolver(&util::ResolveEngineAssetPath);

    // 数学の契約違反を Logger へ流す。Math は Engine に依存できないので、出力先はここで差す。
    // 落とさないのは、ゼロ長ベクトルも特異行列も «ユーザーデータ» で普通に起き、
    // abort すると未保存の作業ごとエディターが死ぬため (MathContract.hpp)。
    math::SetContractHandler([](const math::ContractViolation& v) {
        FBZZ_LOG_ERROR("[%s:%d] %s: %s (%s)",
                       v.file, v.line, v.function, v.message, v.expr);
    });

    // フレームアロケータとメモリ統計はエンジン全体の診断基盤なので、
    // Window / Renderer より先に初期化し、以後のサブシステムから参照できる状態にする。
    constexpr std::size_t FRAME_ALLOCATOR_CAPACITY = 8u * 1024u * 1024u;
    if (!m_memorySystem.Initialize(FRAME_ALLOCATOR_CAPACITY)) {
        FBZZ_LOG_ERROR("Application::Init: MemorySystem initialization failed");
        return false;
    }

    TaskSystem::Init();

    // バックエンドを Window 生成前に確定させ、タイトルへ識別サフィックスを付ける。
    // 同じ backend 値を後段の CreateRenderer にも渡し、選択規則を二重評価しない。
    // preferredBackend (プロジェクト設定) を既定に、コマンドラインがあれば上書きする。
    const renderer::RendererBackend backend = SelectRendererBackend(preferredBackend);
    FBZZ_LOG_INFO("Application::Init: render backend = %s", renderer::ToString(backend));
    Window::Config windowConfigTagged = windowConfig;
    const std::wstring backendName = BackendDisplayName(backend);
    windowConfigTagged.title += L" [" + backendName + L"]";

    m_window = std::make_unique<Window>();
    if (!m_window->Initialize(windowConfigTagged)) {
        FBZZ_LOG_ERROR("Application::Init: failed to create the window");
        return false;
    }
    FBZZ_LOG_INFO("Application::Init: window created (%ux%u)",
                  m_window->GetWidth(), m_window->GetHeight());

    input::Input::Init();
    if (m_window->Startup().Pending()) {
        // 非表示のゲームが別アプリでの入力を拾ったりカーソルを拘束したりしないようにする。
        Cursor::SetWindowActive(false);
    }

    // Standalone はウィンドウ設定のため Init より先に ProjectSettings を読む。
    // 読み込み済みの Submit / Cancel やゲーム固有アクションを既定値で消さない。
    input::InputActionMap::Initialize();

    // バックエンド具象の選択と生成は RendererFactory に集約してある。
    // 合成ルートである Application は RendererBackend を指定するだけで具象を直接知らない。
    FBZZ_LOG_INFO("Application::Init: creating the renderer");
    // 起動画面にも、実際に生成するバックエンドの名前を出す (--renderer=dx11 は DX12 へ倒した後の名前になる)。
    m_window->Startup().Report(L"Initializing " + backendName, 0.13f);
    auto rendererBundle = renderer::CreateRenderer(
        backend,
        m_window->GetHandle(), m_window->GetWidth(), m_window->GetHeight());
    if (!rendererBundle.renderer || !rendererBundle.imguiRenderer) {
        FBZZ_LOG_ERROR("Application::Init: failed to create the renderer (backend=%s) - aborting startup",
                       renderer::ToString(backend));
        m_window->Startup().Fail(L"Failed to initialize " + backendName + L".");
        return false;
    }
    FBZZ_LOG_INFO("Application::Init: renderer created");

    rendererBundle = renderer::EnableRenderThread(std::move(rendererBundle));

    m_renderer = std::move(rendererBundle.renderer);
    m_imguiRenderer = std::move(rendererBundle.imguiRenderer);
    m_renderer->SetRenderWaitPump(&PumpRenderWaitMessages);

    // WM_SIZE をレンダラーのスワップチェーン再構築へ橋渡しする。繋がないと
    // m_width/m_height だけが更新され、バックバッファは起動時の寸法のまま残る。
    // flip-model のスワップチェーンはサイズ不一致を DWM 側の引き伸ばしで吸収するため、
    // エラーも警告も出ないまま描画全体がぼやけ続ける。
    // レンダラー生成後でなければ m_renderer が空。Run() まで遅らせると Init 中に届く
    // WM_SIZE (メニューバー設定やウィンドウ移動) を取りこぼすため、ここで登録する。
    // PollEvents() は BeginFrame() の前に呼ばれるため、このコールバックは常にフレーム外で走る。
    // リサイズドラッグ中の Win32 内部ループから再入した場合も同じ (DX12 側は m_frameOpen を見て保留する)。
    m_window->SetResizeCallback([this](uint32_t width, uint32_t height) {
        if (m_renderer) {
            m_renderer->Resize(width, height);
        }
    });


    // AudioSourceComponent の要求を実 Voice へ変換できるよう、Application を音響の合成ルートにする。
    // Editor と Standalone は同じ AudioManager を各 ProjectRuntime へ渡して利用する。
    m_window->Startup().Report(L"Starting audio", 0.24f);
    m_audioDevice = std::make_unique<audio::XAudio2Device>();
    m_audioManager = std::make_unique<audio::AudioManager>(*m_audioDevice);
    if (!m_audioManager->Init()) {
        FBZZ_LOG_WARN("Application::Init: audio initialization failed - continuing in silent mode");
        m_audioManager.reset();
        m_audioDevice.reset();
    } else {
        FBZZ_LOG_INFO("Application::Init: audio initialized");
    }

    m_sceneManager = std::make_unique<scene::SceneManager>();
    m_sceneManager->SetResourceManager(GetResourceManager());
    m_sceneManager->SetAudioManager(m_audioManager.get());

    FBZZ_LOG_INFO("Application started: %ux%u", m_window->GetWidth(), m_window->GetHeight());
    m_window->Startup().Report(L"Loading asset database", 0.30f);
    return true;
}

void Application::Shutdown() {
    if (m_renderer) {
        m_renderer->WaitForCpuFrame();
    }
    // 描画設定の実体を持っているのは Module 側 (ProjectSettings)。Application より先に
    // 消えることがあるので、参照はここで必ず切っておく。
    m_activeRenderSettings = nullptr;
    renderer::SetShaderPathResolver(nullptr);
    // SceneManager は AudioManager を raw pointer で参照するため、音響より先に参照と Scene を破棄する。
    if (m_sceneManager) {
        m_sceneManager->SetAudioManager(nullptr);
    }
    m_sceneManager.reset();
    if (m_audioManager) {
        m_audioManager->Shutdown();
    }
    m_audioManager.reset();
    m_audioDevice.reset();
    TaskSystem::Shutdown();
    m_imguiRenderer.reset();
    // デバイスを破棄する前に ResourceManager 所有の全 GPU リソースを解放する。
    // ResourceManager は呼び出し側のローカル変数として Application より長く生存するため、
    // 先に renderer を破棄すると Shader 等が D3D の Live Object として報告される。
    if (renderer::ResourceManager* resources = GetResourceManager()) {
        resources->Lifetime().PrepareRendererShutdown();
    }
    m_resourceOwner = 0;
    if (m_renderer) {
        m_renderer->Shutdown();
    }
    (void)profiler::frame_timeline::WriteAfterStop();
    m_renderer.reset();
    if (m_window) {
        m_window->Shutdown();
    }
    m_memorySystem.Shutdown();
    FBZZ_LOG_INFO("Application shutdown (frames: %llu)", Time::frameCount);
    timeEndPeriod(1);
}

void Application::SyncPipelineCacheFile()
{
    if (!m_renderer) {
        return;
    }
    // ルートが変わったかは錠なしの番号で見る。ProjectRoot は索引の錠を取るので、毎フレームは呼ばない (取り込み中に待たされる)。
    const uint64_t version = asset::AssetDatabase::ProjectRootVersion();
    if (version == m_pipelineCacheRootVersion) {
        return;
    }
    m_pipelineCacheRootVersion = version;
    std::string root = asset::AssetDatabase::ProjectRoot();
    if (root == m_pipelineCacheRoot) {
        return;
    }
    m_pipelineCacheRoot = root;
    if (root.empty()) {
        m_renderer->SetPipelineCacheFile({});
        return;
    }
    // バックエンドごとに別のファイルにする。名前の空白はファイル名から落とす ("DirectX 12" → "DirectX12")。
    std::string backend = m_renderer->GetBackendName();
    std::erase(backend, ' ');
    const auto& profile = util::package_user_data::Root();
    const auto cache = profile.empty() ? util::path_util::FromUtf8(root + "Library") : profile / L"Cache";
    m_renderer->SetPipelineCacheFile(cache / L"PipelineCache" / (backend + ".psocache"));
}

bool Application::BeginInputFrame(IModule* module)
{
    Time::Tick();
    {
        auto timelineContext = profiler::frame_timeline::CurrentContext();
        timelineContext.detail = 1;
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::FRAME_TAIL, timelineContext);
        m_renderer->BeginCpuFrame(Time::frameCount);
        SyncPipelineCacheFile();
        if (auto* resources = GetResourceManager()) {
            resources->Lifetime().AdvanceFrame();
        }
        m_memorySystem.BeginFrame();
    }
    profiler::BeginApplicationProfileFrame(GetResourceManager());

    {
        FBZZ_PROFILE_SCOPE("Input::Update");
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::INPUT);
        input::Input::Update();
    }

    {
        FBZZ_PROFILE_SCOPE("Window::PollEvents");
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::WINDOW_EVENTS);
        m_window->PollEvents();
    }

    // 注入はアクション層の評価より前。後に置くと注入した入力がアクションへ届くのが 1 フレーム遅れる。
    if (module) {
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::INPUT_CALLBACKS);
        module->OnInputPolled();
    }

    // PollEvents の後に置くのは、Input::Update() がフレーム先頭で前フレーム状態を
    // 退避するだけで、キーボード/マウスの現在状態は PollEvents 内の Win32 メッセージで
    // 更新されるため。その前で評価すると常に 1 フレーム古い入力を見ることになる。
    {
        FBZZ_PROFILE_SCOPE("InputActionMap::Update");
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::INPUT_ACTIONS);
        Cursor::SampleLockedMouseDelta();
        // 入力の平滑化はプレイヤーの操作感であり、スローモーション演出 (TimeScale)
        // に引きずられて鈍くなるべきではないため unscaledDeltaTime を使う。
        input::InputActionMap::Update(Time::unscaledDeltaTime);
    }
    if (m_window->ShouldClose()) {
        m_renderer->CancelCpuFrame();
        profiler::detail::MarkApplicationFrameElapsedAborted();
        // BeginFrame() 済みの Profiler / MemorySystem を必ず対で閉じる。
        // break 前に EndFrame() することで終了フレームでも診断状態を壊さない。
        profiler::EndApplicationProfileFrame();
        m_memorySystem.EndFrame();
        Quit();
        return false;
    }
    return true;
}

void Application::EndFrame()
{
    profiler::EndApplicationProfileFrame();
    {
        const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::FRAME_TAIL);
        m_memorySystem.EndFrame();
    }
}

void Application::Run()
{
    if (!Init()) {
        return;
    }

    while (m_isRunning) {
        if (!BeginInputFrame(nullptr)) {
            break;
        }

        {
            FBZZ_PROFILE_SCOPE("Renderer::Frame");
            const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::MODULE_RENDER);
            m_renderer->BeginFrame();
            m_renderer->Clear({ 0.10f, 0.15f, 0.25f, 1.0f });
            m_renderer->EndFrame();
        }

        EndFrame();
    }

    Shutdown();
}

bool Application::Run(IModule& module) {
    auto& startup = m_window->Startup();
    // Init() やシーンロードにかかった時間を最初のゲームフレームの DeltaTime に混ぜない。
    // 先に Time::Tick() を呼んで時刻基準を作り、OnInit() 後の最初の Tick で実フレーム時間だけを得る。
    Time::Tick();

    if (!module.OnInit()) {
        startup.Fail(L"Startup initialization failed. Check the log for details.");
        module.OnShutdown();
        return false;
    }

    splash_detail::TextureWait textureWait;
    // エディターは OnInit 内でウォームアップ用に一度黒でクリアする。通常フレームだけを判定する。
    while (m_isRunning) {
        if (!BeginInputFrame(&module)) {
            break;
        }

        // 非同期アセットの完了回収と公開はフレーム境界で行う。Scene 更新と描画記録より前、
        // レンダラーのフレーム外に置くので、このフレームの描画は公開済みの実体だけを見る。
        /// @see Docs/design/asset-streaming.md «責務とスレッド境界»
        {
            FBZZ_PROFILE_SCOPE("AssetStreamer::Pump");
            const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::ASSET_PUMP);
            asset::AssetStreamer::Engine().Pump();
            // 前のフレームで描画が引かなかったテクスチャの利用権を手放す。解放は台帳の猶予と予算が決める。
            asset::StreamedTextureResolver::Engine().EndFrame();
        }

        // 最初の更新でシーンとカメラを確定する。以降、転送中だけ同じ画面を再描画し、
        // タイトル演出や BGM の開始、ゲーム入力を起動画面の裏で進めない。
        const float dt = Time::deltaTime;
        if (!textureWait.Waiting()) {
            {
                const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::MODULE_UPDATE);
                module.OnUpdate(dt);
            }
            {
                const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::MODULE_LATE_UPDATE);
                module.OnLateUpdate(dt);
            }
        }

        // AudioSystem ではなくここで回すのは、AudioSystem が SimOnly で Edit モードでは
        // 走らないため。回収を任せると、Editor のプレビュー再生ぶんが Play 開始まで解放されない。
        if (m_audioManager) {
            const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::AUDIO_UPDATE);
            m_audioManager->Update(textureWait.Waiting() ? 0.0f : dt);
        }

        // 描画スレッドは、このころには前のフレームを終えていることが多いので、テクスチャの差し替えを待たずに公開できる。
        // 描画の記録より前なので、このフレームの描画は公開済みの実体だけを見る。
        {
            FBZZ_PROFILE_SCOPE("AssetStreamer::PublishReady");
            const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::ASSET_PUMP);
            asset::AssetStreamer::Engine().PublishReady();
        }

        {
            const profiler::frame_timeline::Scope timeline(profiler::frame_timeline::Event::MODULE_RENDER);
            module.OnRender();
        }

        EndFrame();
        if (startup.Pending() && m_isRunning) {
            HandOffStartup(textureWait);
        }
    }

    startup.Stop();
    m_renderer->WaitForCpuFrame();
    module.OnShutdown();
    return !startup.Failed();
}

void Application::UpdateStartupTextureWait(splash_detail::TextureWait& textureWait)
{
    // Pump が実体を公開した後、実際にその画像で描画したフレームから引き渡す。
    // エディターは自分の画面を描くだけなので、ゲームの画像を待たない。
    if (IsEditorHosted()) {
        return;
    }
    auto& startup = m_window->Startup();
    const auto pending = asset::StreamedTextureResolver::Engine().PendingTextureCountThisFrame();
    const bool wasWaiting = textureWait.Waiting();
    const bool waiting = textureWait.Update(pending, splash_detail::TextureWait::Clock::now());

    // 待ち始めと待ち終わりの 1 回ずつだけ、起動画面とログへ知らせる。
    if (waiting && !wasWaiting) {
        startup.Report(L"Preparing textures", 0.96f);
        FBZZ_LOG_INFO("Startup: waiting for %zu visible texture references.", pending);
    }
    if (!wasWaiting || waiting) {
        return;
    }
    if (textureWait.Stalled()) {
        FBZZ_LOG_WARN("Startup: texture streaming stalled with %zu references pending.", pending);
    } else {
        FBZZ_LOG_INFO("Startup: all visible texture requests settled (pending=0).");
    }
}

void Application::HandOffStartup(splash_detail::TextureWait& textureWait)
{
    auto& startup = m_window->Startup();
    // 描画スレッドへ積んだだけでは引き渡さない。通常動作中にこの同期は行わない。
    m_renderer->WaitForCpuFrame();
    const auto status = m_renderer->GetPresentStatus();
    UpdateStartupTextureWait(textureWait);

    // 表示の結果と画像の待ち状態から、起動画面を閉じるか・窓だけ先に出すか・失敗とするかを決める。
    switch (splash_detail::DecideHandoff(status, textureWait.Waiting())) {
    case splash_detail::Handoff::FADE:
        startup.Reveal(true);
        Cursor::SetWindowActive(GetForegroundWindow() == m_window->GetHandle());
        if (!IsEditorHosted() && !startup.Cancelled() && Cursor::GetState().windowActive) {
            (void)Cursor::AcquireGameInput();
        }
        break;
    case splash_detail::Handoff::REVEAL_BEHIND:
        startup.Reveal(false);
        break;
    case splash_detail::Handoff::FAIL:
        startup.Fail(L"Could not display the first frame. Check the rendering log for details.");
        Quit();
        break;
    case splash_detail::Handoff::WAIT:
        break;
    }
}

void Application::Quit() {
    m_isRunning = false;
}

} // namespace fbzz::core
