/// @file    StartupSplash.cpp
/// @brief   主ウィンドウを出すまでの独立した起動表示と、設定画面のプレビュー。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <objbase.h>
#include <Engine/Core/Platform/StartupSplash.hpp>
#include <Core/Logger/Logger.hpp>
#include "SplashPainter.hpp"
#include "SplashTransition.hpp"
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <thread>

namespace fbzz::core {
namespace {
using Clock = std::chrono::steady_clock;
constexpr wchar_t SPLASH_CLASS[] = L"FBZZStartupSplash";
constexpr float PREVIEW_SECONDS = 3.0f;
constexpr DWORD REFRESH_MS = 32;

StartupSplash& ActivePreview()
{
    static StartupSplash preview;
    return preview;
}

RECT SplashBounds(HWND mainWindow, bool compact)
{
    // ゲームでは枠を除いた描画領域と同じ位置に置き、最初のフレームとのずれを避ける。
    RECT area{};
    if (mainWindow) {
        GetClientRect(mainWindow, &area);
        MapWindowPoints(mainWindow, nullptr, std::bit_cast<POINT*>(&area), 2);
    } else {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    }
    if (!compact) {
        return area;
    }

    // エディターとプレビューは表示倍率を反映し、小さな画面にも収める。
    const UINT dpi = mainWindow ? GetDpiForWindow(mainWindow) : GetDpiForSystem();
    const int width = std::min<int>({ MulDiv(640, dpi, 96), area.right - area.left,
        (area.bottom - area.top) * 16 / 9 });
    const int height = width * 9 / 16;
    const int x = (area.left + area.right - width) / 2;
    const int y = (area.top + area.bottom - height) / 2;
    return {x, y, x + width, y + height};
}
} // namespace

struct StartupSplash::State {
    Config config; ///< 起動ごとに複製し、スレッドを動かした後は変更しない。
    HWND mainWindow = nullptr; ///< 主ウィンドウ側だけで参照する。プレビューでは空。
    RECT bounds{}; ///< 起動時の表示範囲。スクリーン座標 [px]。
    bool activate = false; ///< 自動 Play とプレビューではフォーカスを奪わない。
    bool revealed = false; ///< 主ウィンドウを表示済みか。遮蔽時の再表示を防ぐ。
    std::atomic<HWND> popup = nullptr; ///< 表示スレッドが所有する表示中の窓。
    std::atomic<bool> initialized = false; ///< 窓の生成結果が確定したら通知する。
    std::atomic<bool> cancelled = false; ///< 閉じる操作を主スレッドへ伝える。
    std::atomic<bool> fading = false; ///< 通常画面の表示が成功した。
    std::atomic<bool> done = false; ///< 表示中の窓と画像資源を解放済み。
    std::mutex mutex; ///< 進捗とラベルを一組で渡すための排他。
    std::wstring status = L"Starting FBZZ Engine"; ///< 現在進めている初期化処理。
    float progress = 0.04f; ///< 現在の初期化段階を示す進捗 [0, 1]。
    Clock::time_point started{}; ///< 表示開始時刻。initialized の通知後に主スレッドも参照する。
    std::unique_ptr<SplashPainter> painter; ///< 表示スレッドで COM の初期化後に作成し、終了前に破棄する。
    std::jthread worker; ///< 他のメンバーが生きているうちに停止して合流する。

    float Elapsed() const
    {
        return std::chrono::duration<float>(Clock::now() - started).count();
    }

    void Paint(HWND hwnd)
    {
        // 画像のデコードや転送中も主スレッドが次の段階へ進めるよう、文字列だけをロック内で複製する。
        std::wstring label;
        float fraction;
        {
            std::lock_guard lock(mutex);
            label = status;
            fraction = progress;
        }
        if (!mainWindow) {
            fraction = std::min(1.0f, Elapsed() / PREVIEW_SECONDS);
        }
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd, &paint);
        RECT area{};
        GetClientRect(hwnd, &area);
        painter->Paint(dc, area.right, area.bottom, label, fraction, Elapsed());
        EndPaint(hwnd, &paint);
    }

    static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
    {
        if (message == WM_NCCREATE) {
            const auto* create = std::bit_cast<const CREATESTRUCTW*>(lp);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, std::bit_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* state = std::bit_cast<State*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!state) {
            return DefWindowProcW(hwnd, message, wp, lp);
        }
        if (message == WM_ERASEBKGND) {
            return 1;
        }
        if (message == WM_MOUSEACTIVATE && state->fading) {
            return MA_NOACTIVATEANDEAT;
        }
        if (message == WM_PAINT) {
            state->Paint(hwnd);
            return 0;
        }
        if (message == WM_CLOSE || (!state->mainWindow && message == WM_LBUTTONUP)) {
            state->cancelled = true;
            return 0;
        }
        return DefWindowProcW(hwnd, message, wp, lp);
    }

    HWND CreatePopup()
    {
        WNDCLASSW windowClass{};
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.lpfnWndProc = Procedure;
        windowClass.lpszClassName = SPLASH_CLASS;
        windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
        windowClass.hIcon = LoadIconW(windowClass.hInstance, MAKEINTRESOURCEW(101));
        if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return nullptr;
        }
        // 所有関係を作ると Win32 の入力キューが結合されて長い初期化中に表示側も止まる。
        const DWORD flags = WS_EX_LAYERED | (activate ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
        return CreateWindowExW(flags, SPLASH_CLASS, config.title.c_str(), WS_POPUP,
            bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, windowClass.hInstance, this);
    }

    void Animate(HWND hwnd, std::stop_token stop)
    {
        // プレビューは同じ描画経路で自動終了する。通常起動は主画面の提出が済むまで待つ。
        float fadeStart = mainWindow ? -1.0f : PREVIEW_SECONDS;
        while (!stop.stop_requested() && !cancelled) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            const float elapsed = Elapsed();
            if (fadeStart < 0.0f && fading) {
                fadeStart = elapsed;
            }
            if (fadeStart >= 0.0f) {
                const float opacity = splash_detail::Opacity(elapsed, fadeStart, config.settings.fadeDuration);
                if (opacity <= 0.0f) {
                    break;
                }
                SetLayeredWindowAttributes(hwnd, 0, static_cast<BYTE>(255.0f * opacity), LWA_ALPHA);
            }
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
            MsgWaitForMultipleObjectsEx(0, nullptr, REFRESH_MS, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
    }

    void Run(std::stop_token stop)
    {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        painter = std::make_unique<SplashPainter>(config.settings, config.projectRoot, config.editor, config.title);
        HWND hwnd = CreatePopup();
        if (hwnd && !SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA)) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        started = Clock::now();
        popup = hwnd;
        initialized = true;
        initialized.notify_one();
        if (hwnd) {
            ShowWindow(hwnd, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
            Animate(hwnd, stop);
            popup = nullptr;
            DestroyWindow(hwnd);
        }
        painter.reset();
        if (SUCCEEDED(com)) {
            CoUninitialize();
        }
        done = true;
    }
};

StartupSplash::StartupSplash() = default;
StartupSplash::~StartupSplash() = default;

StartupSplash::Config StartupSplash::Game(const SplashSettings& settings, const std::filesystem::path& projectRoot,
    const std::wstring& title, bool editorPlay)
{
    Config config{settings, projectRoot, title, false, editorPlay};
    if (editorPlay) {
        config.settings.minimumDuration = 0.0f;
    }
    return config;
}

bool StartupSplash::Preview(const SplashSettings& settings, const std::filesystem::path& projectRoot,
    const std::wstring& gameTitle)
{
    if (!settings.enabled) {
        return false;
    }
    auto& preview = ActivePreview();
    preview.Begin(nullptr, Game(settings, projectRoot, gameTitle, false), false);
    return preview.m_state->popup.load() != nullptr;
}

void StartupSplash::ClosePreview()
{
    ActivePreview().Stop();
}

void StartupSplash::Begin(HWND mainWindow, const Config& config, bool activate)
{
    Stop();
    m_state = std::make_unique<State>();
    State& state = *m_state;
    state.config = config;
    state.mainWindow = mainWindow;
    state.activate = activate;
    m_pending = true;
    m_failed = false;
    if (!config.settings.enabled) {
        return;
    }

    state.bounds = SplashBounds(mainWindow, config.editor || !mainWindow);
    state.worker = std::jthread([&state](std::stop_token stop) { state.Run(stop); });
    // 作成の成否だけを待ち、画像の読み込みや初期化の終了は待たない。
    state.initialized.wait(false);
    if (!state.popup.load()) {
        FBZZ_LOG_WARN("Startup splash unavailable. The main window will open after its first frame.");
    } else {
        FBZZ_LOG_INFO("Startup splash created (%ldx%ld, editor=%d).",
            state.bounds.right - state.bounds.left, state.bounds.bottom - state.bounds.top, config.editor);
    }
}

void StartupSplash::Report(const std::wstring& status, float progress)
{
    if (!m_pending) {
        return;
    }
    std::lock_guard lock(m_state->mutex);
    m_state->status = status;
    m_state->progress = std::clamp(progress, m_state->progress, 1.0f);
}

bool StartupSplash::Cancelled() const
{
    return m_state && m_state->cancelled;
}

void StartupSplash::Reveal(bool presented)
{
    if (!m_pending || Cancelled()) {
        return;
    }
    State& state = *m_state;
    // 最低表示時間には初期化も含む。待機中にゲームの更新を進めず、Win32 の送信メッセージを処理する。
    while (presented && state.popup.load() && state.Elapsed() < state.config.settings.minimumDuration) {
        MSG message{};
        (void)PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    if (Cancelled()) {
        return;
    }

    // 通常画面は起動画面のすぐ下に出す。別アプリへ切り替えた場合はフォーカスを取り返さない。
    if (!state.revealed) {
        const HWND popup = state.popup.load();
        const bool activate = state.activate && (!popup || GetForegroundWindow() == popup);
        // スクリプトが初期化中に画面モードを変更した場合も、切り替え前にロゴの位置を合わせる。
        if (popup && !state.config.editor) {
            const RECT area = SplashBounds(state.mainWindow, false);
            if (!EqualRect(&state.bounds, &area)) {
                SetWindowPos(popup, nullptr, area.left, area.top, area.right - area.left, area.bottom - area.top,
                    SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            }
        }
        if (!popup || !SetWindowPos(state.mainWindow, popup, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)) {
            ShowWindow(state.mainWindow, activate ? SW_SHOW : SW_SHOWNOACTIVATE);
        }
        if (activate) {
            SetForegroundWindow(state.mainWindow);
            if (popup) {
                SetWindowPos(popup, HWND_TOP, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
            }
        }
        state.revealed = true;
    }
    if (presented) {
        FBZZ_LOG_INFO("Startup: first normal frame presented (splash=%d, elapsed=%.3fs).",
            state.popup.load() != nullptr, state.initialized ? state.Elapsed() : 0.0f);
        Report(L"Ready", 1.0f);
        state.fading = true;
        m_pending = false;
        Collect();
    }
}

void StartupSplash::Fail(const std::wstring& reason)
{
    if (!m_pending) {
        return;
    }
    const bool interactive = m_state->activate && !m_state->config.editorPlay && !Cancelled();
    m_failed = true;
    Stop();
    FBZZ_LOG_ERROR("Startup: %ls", reason.c_str());
    if (interactive) {
        MessageBoxW(nullptr, reason.c_str(), L"FBZZ", MB_OK | MB_ICONERROR);
    }
}

void StartupSplash::Collect()
{
    if (m_state && !m_pending && (!m_state->worker.joinable() || m_state->done)) {
        Stop();
    }
}

void StartupSplash::Stop()
{
    m_pending = false;
    m_state.reset();
}
} // namespace fbzz::core
