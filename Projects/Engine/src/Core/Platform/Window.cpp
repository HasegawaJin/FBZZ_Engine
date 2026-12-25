/// @file    Window.cpp
/// @brief   Win32 ウィンドウの生成とメッセージ処理。
/// @author  Hasegawa Jin
/// @date    2026-05-21
/// @note Input へのメッセージ転送、リサイズ通知、WndProc フックをまとめる。
/// @note Renderer / ImGui とはコールバックで疎結合に接続する。

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include "Engine/Core/Platform/Window.hpp"
#include "Engine/Core/Platform/Cursor.hpp"
#include <Core/Logger/Logger.hpp>
#include "Engine/Input/Input.hpp"
#include <Core/Util/PathUtil.hpp>
#include "LockedMouseMotion.hpp"
#include "WindowClientCursor.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <shellapi.h>
#include <ole2.h>
#include <oleidl.h>
#include <algorithm>
#include <bit>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
/// @note uuid.lib は IID_IDropTarget / IID_IUnknown の解決に要る。
#pragma comment(lib, "uuid.lib")

#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

/// @note WM_DPICHANGED は Windows 8.1 SDK (WINVER >= 0x0603) 以降でのみ定義される。古い SDK で
/// @note ビルドされても WndProc の case が消えないよう、値を明示して補う。
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

using namespace fbzz::core;

namespace
{
    constexpr wchar_t kWindowClassName[] = L"FBZZWindowClass";
    constexpr int kDefaultApplicationIconId = 101;
    constexpr USHORT RAW_INPUT_GENERIC_DESKTOP = 0x01;
    constexpr USHORT RAW_INPUT_MOUSE = 0x02;

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-rawinputdevice RAWINPUTDEVICE の前景登録と宛先。
    void RegisterRelativeMouse(HWND hwnd)
    {
        // メインウィンドウを宛先にし、分離した Game View からも同じ集約経路へ送る。
        const RAWINPUTDEVICE mouse{RAW_INPUT_GENERIC_DESKTOP, RAW_INPUT_MOUSE, 0, hwnd};
        if (!RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
            FBZZ_LOG_WARN("Raw mouse registration failed (%lu); using cursor position delta.", GetLastError());
    }

    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/ns-winuser-rawmouse RAWMOUSE の相対移動と絶対座標。
    void ReadRelativeMouse(LPARAM lParam)
    {
        RAWINPUT raw{};
        UINT size = sizeof(raw);
        if (GetRawInputData(std::bit_cast<HRAWINPUT>(lParam), RID_INPUT, &raw, &size,
                            sizeof(RAWINPUTHEADER)) != sizeof(raw)
            || raw.header.dwType != RIM_TYPEMOUSE
            || (raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) != 0) {
            return;
        }
        cursor_detail::HandleRelativeMouseMotion(raw.data.mouse.lLastX, raw.data.mouse.lLastY);
    }

    void EnableDpiAwareness()
    {
        // 正規の宣言は CMake/FBZZApp.manifest 側で、ローダーが起動時に適用するため、ここに
        // 来た時点で既に PerMonitorV2 が確定し FALSE を返すのが正常系 (ERROR_ACCESS_DENIED)。
        // マニフェストが剥がれたビルド (手製 exe・旧 SDK 経由の外部ゲーム) への保険として残す。
        if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
            SetProcessDPIAware();
        }

        // DPI 非対応のまま起動すると Windows がウィンドウ全体をビットマップ拡大し、100%
        // 以外の環境で UI と文字が滲む。宣言の成否ではなく確定後の実値をログへ残す。
        const DPI_AWARENESS awareness =
            GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext());
        switch (awareness) {
        case DPI_AWARENESS_PER_MONITOR_AWARE:
            FBZZ_LOG_INFO("Window: DPI awareness = Per-Monitor (system DPI=%u)", GetDpiForSystem());
            break;
        case DPI_AWARENESS_SYSTEM_AWARE:
            FBZZ_LOG_WARN("Window: DPI awareness = System only. The window blurs when moved to a monitor with a different DPI");
            break;
        case DPI_AWARENESS_UNAWARE:
            FBZZ_LOG_ERROR("Window: started without DPI awareness - the OS scales the whole window, "
                           "so the UI and text look blurry. Check that the manifest (CMake/FBZZApp.manifest) is embedded");
            break;
        default:
            FBZZ_LOG_WARN("Window: could not determine the DPI awareness (awareness=%d)",
                          static_cast<int>(awareness));
            break;
        }
    }

    bool AdjustWindowRectForDpi(RECT& rect, DWORD style, DWORD exStyle, UINT dpi)
    {
        if (AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, dpi)) {
            return true;
        }

        return AdjustWindowRectEx(&rect, style, FALSE, exStyle) != FALSE;
    }

    /// @brief 最後に調べたモニターと、その解像度の一覧。
    /// @note 1 回の列挙に 50 ms ほどかかり、設定画面を持つシーンは開くたびに求めるため、画面の構成が変わるまで使い回す。
    struct MonitorModes {
        std::wstring device; ///< 調べたモニターの装置名。
        std::vector<std::pair<uint32_t, uint32_t>> sizes; ///< 大きい順の解像度。まだ調べていなければ空。
    };

    MonitorModes s_monitorModes; ///< ウィンドウと同じく、メインスレッドだけで読み書きする。

    /// @note ウィンドウが載っているモニターの矩形。取得できなければプライマリの画面サイズ。
    RECT GetMonitorRectFor(HWND hwnd)
    {
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);

        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(MONITORINFO);
        if (!GetMonitorInfoW(monitor, &monitorInfo)) {
            return { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        }

        return monitorInfo.rcMonitor;
    }

    RECT GetPrimaryWorkArea()
    {
        POINT origin{ 0, 0 };
        HMONITOR monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);

        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(MONITORINFO);
        if (!GetMonitorInfoW(monitor, &monitorInfo)) {
            return { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        }

        return monitorInfo.rcWork;
    }

    RECT CalculateInitialWindowRect(uint32_t desiredClientWidth, uint32_t desiredClientHeight,
                                    DWORD style, DWORD exStyle, UINT dpi)
    {
        const RECT work = GetPrimaryWorkArea();
        const int workWidth  = work.right - work.left;
        const int workHeight = work.bottom - work.top;

        RECT frameRect = { 0, 0, 0, 0 };
        AdjustWindowRectForDpi(frameRect, style, exStyle, dpi);

        const int horizontalFrame = (frameRect.right - frameRect.left);
        const int verticalFrame   = (frameRect.bottom - frameRect.top);

        const int clientWidth = (std::max)(1, (std::min)(
            static_cast<int>(desiredClientWidth),
            workWidth - horizontalFrame));
        const int clientHeight = (std::max)(1, (std::min)(
            static_cast<int>(desiredClientHeight),
            workHeight - verticalFrame));

        RECT windowRect = { 0, 0, clientWidth, clientHeight };
        AdjustWindowRectForDpi(windowRect, style, exStyle, dpi);

        const int windowWidth  = windowRect.right - windowRect.left;
        const int windowHeight = windowRect.bottom - windowRect.top;

        const int x = work.left + (std::max)(0, (workWidth  - windowWidth)  / 2);
        const int y = work.top  + (std::max)(0, (workHeight - windowHeight) / 2);

        return {
            static_cast<LONG>(x),
            static_cast<LONG>(y),
            static_cast<LONG>(x + windowWidth),
            static_cast<LONG>(y + windowHeight)
        };
    }

    /// @name OLE ドロップターゲット
    /// @note WM_DROPFILES はドロップ確定時しか発火せずドラッグ中の位置が取れないため、DragEnter/
    /// @note DragOver でドロップ前の位置を通知できる OLE の IDropTarget を使う。

    /// @note IDataObject から CF_HDROP のファイルパス群を UTF-8 で取り出す。
    std::vector<std::string> ExtractHdropPaths(IDataObject* data)
    {
        std::vector<std::string> paths;
        if (!data) {
            return paths;
        }
        FORMATETC fmt{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM stg{};
        if (data->GetData(&fmt, &stg) != S_OK) {
            return paths;
        }
        if (HDROP hdrop = static_cast<HDROP>(GlobalLock(stg.hGlobal))) {
            const UINT count = DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
            paths.reserve(count);
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
                if (len == 0) {
                    continue;
                }
                std::wstring wpath(len, L'\0');
                DragQueryFileW(hdrop, i, wpath.data(), len + 1);
                paths.push_back(fbzz::util::path_util::ToUtf8(std::filesystem::path(wpath)));
            }
            GlobalUnlock(stg.hGlobal);
        }
        ReleaseStgMedium(&stg);
        return paths;
    }

    bool DataHasFiles(IDataObject* data)
    {
        if (!data) {
            return false;
        }
        FORMATETC fmt{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        return data->QueryGetData(&fmt) == S_OK;
    }

    class FileDropTarget final : public IDropTarget
    {
    public:
        FileDropTarget(Window* window, HWND hwnd) : m_window(window), m_hwnd(hwnd) {}

        /// @note COM の最終 Release まで単独所有を保ち、戻り値は参照カウント操作用の借用とする。
        static FileDropTarget* Create(Window* window, HWND hwnd)
        {
            auto owner = std::make_unique<FileDropTarget>(window, hwnd);
            auto* target = owner.get();
            target->m_lifetime = std::move(owner);
            return target;
        }

        /// @note COM オブジェクト共通の IUnknown。
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
        {
            if (riid == IID_IUnknown || riid == IID_IDropTarget) {
                *ppv = static_cast<IDropTarget*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refCount; }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const ULONG r = --m_refCount;
            if (r == 0) {
                auto retired = std::move(m_lifetime);
            }
            return r;
        }

        /// @note ドラッグ＆ドロップ受け取り側の IDropTarget。
        HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override
        {
            m_hasFiles = m_window && !m_window->IsLoading() && DataHasFiles(data);
            if (effect) {
                *effect = m_hasFiles ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            }
            if (m_hasFiles) {
                NotifyOver(pt);
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override
        {
            const bool canDrop = m_hasFiles && m_window && !m_window->IsLoading();
            if (effect) {
                *effect = canDrop ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            }
            if (canDrop) {
                NotifyOver(pt);
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE DragLeave() override
        {
            m_hasFiles = false;
            if (m_window) {
                m_window->InvokeFileDragLeave();
            }
            return S_OK;
        }
        HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override
        {
            m_hasFiles = false;
            if (m_window && m_window->IsLoading()) {
                if (effect) {
                    *effect = DROPEFFECT_NONE;
                }
                m_window->InvokeFileDragLeave();
                return S_OK;
            }
            if (effect) {
                *effect = DROPEFFECT_COPY;
            }
            POINT p{ pt.x, pt.y };
            ScreenToClient(m_hwnd, &p);
            const std::vector<std::string> paths = ExtractHdropPaths(data);
            if (m_window) {
                m_window->InvokeFileDrop(paths, p.x, p.y);
                m_window->InvokeFileDragLeave();
            }
            return S_OK;
        }

    private:
        void NotifyOver(POINTL pt)
        {
            POINT p{ pt.x, pt.y };
            ScreenToClient(m_hwnd, &p);
            if (m_window) {
                m_window->InvokeFileDragOver(p.x, p.y);
            }
        }

        std::unique_ptr<FileDropTarget> m_lifetime; ///< 自分自身を所有するスマートポインター。参照が尽きるまでドロップターゲットを生かす。
        Window* m_window  = nullptr; ///< 通知先のウィンドウ。
        HWND    m_hwnd    = nullptr; ///< ドロップを受けるウィンドウのハンドル。
        ULONG   m_refCount = 1; ///< COM の参照カウント。
        bool    m_hasFiles = false; ///< ドラッグ中のデータがファイルを含むか。
    };

    HICON LoadApplicationIcon(HINSTANCE instance, int size)
    {
        // Window クラスにアイコンを設定しないと exe 埋め込みアイコンがタイトルバーや Alt+Tab に
        // 反映されない環境がある。LR_SHARED で HICON の寿命を OS 管理にし、Window 側は解放しない。
        return static_cast<HICON>(LoadImageW(
            instance,
            MAKEINTRESOURCEW(kDefaultApplicationIconId),
            IMAGE_ICON,
            size,
            size,
            LR_DEFAULTCOLOR | LR_SHARED));
    }
}

struct Window::PlacementState {
    WINDOWPLACEMENT m_value{sizeof(WINDOWPLACEMENT)};
};

Window::Window() : m_placement(std::make_unique<PlacementState>()) {}
Window::~Window() = default;

bool Window::Initialize(const Config& config)
{
    EnableDpiAwareness();

    m_title = config.title;
    m_width  = config.width;
    m_height = config.height;

    WNDCLASSEXW wc{};
    HINSTANCE instance = GetModuleHandleW(nullptr);
    wc.cbSize        = sizeof(WNDCLASSEXW);
    wc.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = instance;
    wc.hIcon         = LoadApplicationIcon(instance, GetSystemMetrics(SM_CXICON));
    wc.hIconSm       = LoadApplicationIcon(instance, GetSystemMetrics(SM_CXSMICON));
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClassName;

    RegisterClassExW(&wc);

    const DWORD style   = WS_OVERLAPPEDWINDOW;
    const DWORD exStyle = 0;

    const UINT dpi = GetDpiForSystem();
    const RECT windowRect = CalculateInitialWindowRect(config.width, config.height, style, exStyle, dpi);

    m_hwnd = CreateWindowExW(
        exStyle,
        kWindowClassName,
        config.title.c_str(),
        style,
        windowRect.left, windowRect.top,
        windowRect.right - windowRect.left,
        windowRect.bottom - windowRect.top,
        nullptr, nullptr,
        instance,
        this);

    assert(m_hwnd && "Window creation failed");
    if (!m_hwnd) {
        return false;
    }
    RegisterRelativeMouse(m_hwnd);

    // ダークモード有効化
    BOOL darkMode = TRUE;
    DwmSetWindowAttribute(m_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &darkMode, sizeof(darkMode));

    // エクスプローラーからのファイル D&D を OLE ドロップターゲットとして受け付ける。OLE なら
    // ドロップ確定前のドラッグオーバー位置を取得でき、取り込み先フォルダをリアルタイムで
    // ハイライトできる (WM_DROPFILES では不可能)。
    if (SUCCEEDED(OleInitialize(nullptr))) {
        m_oleInitialized = true;
        // ref=1 (自分の参照)
        auto* target = FileDropTarget::Create(this, m_hwnd);
        if (RegisterDragDrop(m_hwnd, target) == S_OK) {
            // RegisterDragDrop が AddRef 済み。自分の初期参照は手放し、OLE 側の 1 参照だけ残す。
            // Shutdown の RevokeDragDrop が最後の参照を返却して破棄する。
            m_dropTarget = target;
            target->Release();
        } else {
            target->Release();
        }
    }

    // 自動 Play は通常のウィンドウを描画できるが、アクティブ化してはならない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-showwindow
    if (!config.hidden && !config.startup) {
        ShowWindow(m_hwnd, Cursor::IsPhysicalInputAllowed() ? SW_SHOW : SW_SHOWNOACTIVATE);
        UpdateWindow(m_hwnd);
    }

    RECT clientRect{};
    GetClientRect(m_hwnd, &clientRect);
    m_width  = static_cast<uint32_t>(clientRect.right - clientRect.left);
    m_height = static_cast<uint32_t>(clientRect.bottom - clientRect.top);

    // ウィンドウへ戻したときの寸法の初期値。CalculateInitialWindowRect が
    // 作業領域に収まるようクランプしているため、config の値ではなく実寸を覚える。
    m_windowedWidth  = m_width;
    m_windowedHeight = m_height;

    if (config.fullscreen) {
        SetWindowMode(WindowMode::BorderlessFullscreen);
    }
    if (!config.hidden && config.startup) {
        m_startup.Begin(m_hwnd, *config.startup, Cursor::IsPhysicalInputAllowed());
    }

    return m_hwnd != nullptr;
}

void Window::SetWindowMode(WindowMode mode)
{
    if (!m_hwnd || mode == m_windowMode) {
        return;
    }

    // 起動中の解像度変更でも、非表示の主画面を先に見せない。
    const LONG_PTR visibility = GetWindowLongPtrW(m_hwnd, GWL_STYLE) & WS_VISIBLE;
    if (mode == WindowMode::BorderlessFullscreen) {
        // 復帰用にウィンドウ配置を控える。WS_OVERLAPPEDWINDOW を戻すだけでは
        // 位置とサイズがフルスクリーンのまま残る。
        m_placement->m_value.length = sizeof(WINDOWPLACEMENT);
        m_hasWindowedPlacement = GetWindowPlacement(m_hwnd, &m_placement->m_value) != FALSE;

        const RECT monitor = GetMonitorRectFor(m_hwnd);
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, WS_POPUP | visibility);
        SetWindowPos(m_hwnd, HWND_TOP,
                     monitor.left, monitor.top,
                     monitor.right - monitor.left,
                     monitor.bottom - monitor.top,
                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER
                     | (Cursor::IsPhysicalInputAllowed() ? 0u : SWP_NOACTIVATE | SWP_NOZORDER));
    } else {
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | visibility);
        if (m_hasWindowedPlacement) {
            auto placement = m_placement->m_value;
            if (!visibility) {
                placement.showCmd = SW_HIDE;
            } else if (placement.showCmd == SW_HIDE) {
                placement.showCmd = Cursor::IsPhysicalInputAllowed() ? SW_SHOW : SW_SHOWNOACTIVATE;
            } else if (!Cursor::IsPhysicalInputAllowed()) {
                placement.showCmd = SW_SHOWNOACTIVATE;
            }
            SetWindowPlacement(m_hwnd, &placement);
        }
        // 新しい枠を反映させる。SetWindowPlacement だけでは非クライアント領域が再計算されない。
        SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED
                     | (Cursor::IsPhysicalInputAllowed() ? 0u : SWP_NOACTIVATE));
    }

    m_windowMode = mode;

    // フルスクリーン中に要求されたウィンドウ寸法をここで反映する。
    if (mode == WindowMode::Windowed) {
        ApplyWindowedClientSize(m_windowedWidth, m_windowedHeight);
    }

    // 実寸は WM_SIZE で更新されるが、ここでも取り直しておく。SetWindowPos は WM_SIZE を
    // 同期的に届けるとは限らず、直後に GetWidth() を読む呼び出し側 (Option 画面) が
    // 1 フレーム古い値を見ることがある。
    RECT clientRect{};
    if (GetClientRect(m_hwnd, &clientRect)) {
        m_width  = static_cast<uint32_t>(clientRect.right - clientRect.left);
        m_height = static_cast<uint32_t>(clientRect.bottom - clientRect.top);
    }
}

void Window::SetClientSize(uint32_t width, uint32_t height)
{
    if (width == 0 || height == 0) {
        return;
    }

    m_windowedWidth  = width;
    m_windowedHeight = height;

    // フルスクリーン中はモニター解像度が優先。覚えるだけで画面は変えない。
    if (!m_hwnd || m_windowMode != WindowMode::Windowed) {
        return;
    }
    ApplyWindowedClientSize(width, height);
}

void Window::ApplyWindowedClientSize(uint32_t width, uint32_t height)
{
    if (!m_hwnd || width == 0 || height == 0) {
        return;
    }

    const DWORD style   = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_STYLE));
    const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE));
    const UINT  dpi     = GetDpiForWindow(m_hwnd);

    RECT rect{ 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
    AdjustWindowRectForDpi(rect, style, exStyle, dpi);

    // 位置は動かさない。解像度を変えるたびにウィンドウが飛ぶのは操作として不快。
    SetWindowPos(m_hwnd, nullptr, 0, 0,
                 rect.right - rect.left, rect.bottom - rect.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOOWNERZORDER
                 | (Cursor::IsPhysicalInputAllowed() ? 0u : SWP_NOACTIVATE));
}

void Window::GetMonitorSize(uint32_t& outWidth, uint32_t& outHeight) const
{
    const RECT monitor = GetMonitorRectFor(m_hwnd);
    outWidth  = static_cast<uint32_t>(monitor.right - monitor.left);
    outHeight = static_cast<uint32_t>(monitor.bottom - monitor.top);
}

std::vector<std::pair<uint32_t, uint32_t>> Window::EnumerateResolutions() const
{
    std::vector<std::pair<uint32_t, uint32_t>> modes;

    MONITORINFOEXW info{};
    info.cbSize = sizeof(MONITORINFOEXW);
    HMONITOR monitor = MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST);
    const std::wstring device = GetMonitorInfoW(monitor, &info) ? info.szDevice : L"";
    if (!s_monitorModes.sizes.empty() && s_monitorModes.device == device) {
        return s_monitorModes.sizes;
    }
    const wchar_t* deviceName = device.empty() ? nullptr : device.c_str();

    DEVMODEW mode{};
    mode.dmSize = sizeof(DEVMODEW);
    for (DWORD index = 0; EnumDisplaySettingsW(deviceName, index, &mode); ++index) {
        // リフレッシュレートと色深度違いで同じ寸法が何度も出る。寸法だけを見て畳む。
        const std::pair<uint32_t, uint32_t> entry{
            static_cast<uint32_t>(mode.dmPelsWidth),
            static_cast<uint32_t>(mode.dmPelsHeight)
        };
        if (entry.first < 640u || entry.second < 480u) {
            continue;
        }
        if (std::find(modes.begin(), modes.end(), entry) == modes.end()) {
            modes.push_back(entry);
        }
    }

    // 大きい順。Option のドロップダウンは上が最大解像度である方が選びやすい。
    std::sort(modes.begin(), modes.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) {
            return a.first > b.first;
        }
        return a.second > b.second;
    });
    s_monitorModes = { device, modes };

    // 列挙に失敗するのはリモートデスクトップ等の特殊な表示ドライバー。
    // 空を返すと Option の解像度欄が消えるので、現在の寸法だけは必ず 1 つ入れる。
    if (modes.empty()) {
        uint32_t width = 0, height = 0;
        GetMonitorSize(width, height);
        if (width > 0 && height > 0) {
            modes.emplace_back(width, height);
        }
    }

    return modes;
}

void Window::Shutdown()
{
    StartupSplash::ClosePreview();
    m_startup.Stop();
    Cursor::ResetForEditor();
    if (!m_hwnd) {
        return;
    }

    // OLE ドロップターゲットを解除する。RevokeDragDrop が最後の参照を解放し FileDropTarget を delete する。
    if (m_dropTarget) {
        RevokeDragDrop(m_hwnd);
        m_dropTarget = nullptr;
    }
    if (m_oleInitialized) {
        OleUninitialize();
        m_oleInitialized = false;
    }

    DestroyWindow(m_hwnd);
    m_hwnd = nullptr;
}

void Window::SetTitle(const std::wstring& title)
{
    m_title = title;
    if (m_hwnd && !IsLoading()) {
        SetWindowTextW(m_hwnd, title.c_str());
    }
}

namespace {

thread_local Window* s_loadingWindow = nullptr;
thread_local std::chrono::steady_clock::time_point s_nextLoadingPoll;
thread_local std::chrono::steady_clock::time_point s_showLoadingPanelAfter;

constexpr wchar_t LOADING_PANEL_CLASS[] = L"FBZZLoadingPanel";

LRESULT CALLBACK LoadingPanelProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCHITTEST) {
        return HTTRANSPARENT;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg != WM_PAINT) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(hwnd, &paint);
    RECT area{};
    GetClientRect(hwnd, &area);
    FillRect(dc, &area, GetSysColorBrush(COLOR_WINDOW));

    const auto scale = [dpi = GetDpiForWindow(hwnd)](int value) { return MulDiv(value, dpi, 96); };
    RECT label{scale(18), scale(14), area.right - scale(18), scale(38)};
    wchar_t status[512]{};
    GetWindowTextW(hwnd, status, static_cast<int>(std::size(status)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    const HGDIOBJ previousFont = SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    DrawTextW(dc, status, -1, &label, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, previousFont);

    const RECT track{label.left, scale(46), label.right, scale(53)};
    FillRect(dc, &track, GetSysColorBrush(COLOR_3DSHADOW));
    const LONG span = track.right - track.left;
    const LONG segment = span / 4;
    const LONG offset = static_cast<LONG>((GetTickCount64() % 1500) * (span + segment) / 1500);
    const RECT activity{(std::max)(track.left, track.left + offset - segment), track.top,
        (std::min)(track.right, track.left + offset), track.bottom};
    FillRect(dc, &activity, GetSysColorBrush(COLOR_HIGHLIGHT));
    EndPaint(hwnd, &paint);
    return 0;
}

/// @see https://learn.microsoft.com/en-us/windows/win32/winmsg/window-features#owned-windows 所有ウィンドウの最小化に追従する被所有ウィンドウの規定。
HWND CreateLoadingPanel(HWND owner, const std::wstring& status)
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = LoadingPanelProc;
    windowClass.lpszClassName = LOADING_PANEL_CLASS;
    if (!RegisterClassW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return nullptr;
    }
    return CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, LOADING_PANEL_CLASS, status.c_str(),
        WS_POPUP | WS_BORDER, 0, 0, 0, 0, owner, nullptr, instance, nullptr);
}

void UpdateLoadingPanel(HWND panel, HWND owner)
{
    RECT client{};
    GetClientRect(owner, &client);
    POINT center{client.right / 2, client.bottom / 2};
    ClientToScreen(owner, &center);
    const UINT dpi = GetDpiForWindow(owner);
    const int width = MulDiv(420, dpi, 96);
    const int height = MulDiv(72, dpi, 96);
    const RECT bounds{center.x - width / 2, center.y - height / 2,
        center.x - width / 2 + width, center.y - height / 2 + height};
    RECT current{};
    GetWindowRect(panel, &current);
    if (!EqualRect(&bounds, &current) || !IsWindowVisible(panel)) {
        SetWindowPos(panel, nullptr, bounds.left, bounds.top, width, height,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    RedrawWindow(panel, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
}

/// @note エディター本体が編集コマンドを無視している場合も、分離したエディターパネルは入力を受け取れる。
void DisableOwnedWindows(HWND owner, std::vector<HWND>& disabled)
{
    struct Enumeration {
        HWND owner; ///< 所有ウィンドウを無効化する対象の親ウィンドウ。
        std::vector<HWND>& disabled; ///< 無効化したウィンドウの記録先。
    } enumeration{owner, disabled};
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
        auto& context = *std::bit_cast<Enumeration*>(data);
        if (hwnd != context.owner && GetAncestor(hwnd, GA_ROOTOWNER) == context.owner && IsWindowEnabled(hwnd)) {
            context.disabled.push_back(hwnd);
            EnableWindow(hwnd, FALSE);
        }
        return TRUE;
    }, std::bit_cast<LPARAM>(&enumeration));
}

} // namespace

Window::LoadingScope::LoadingScope(Window& window, const std::wstring& status)
{
    if (s_loadingWindow || !window.m_hwnd) {
        return;
    }
    m_window = &window;
    s_loadingWindow = &window;
    s_nextLoadingPoll = {};
    s_showLoadingPanelAfter = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
    window.m_loadingStatus = status;
    if (window.m_startup.Pending()) {
        window.m_startup.Report(status, 0.68f);
    }
    DisableOwnedWindows(window.m_hwnd, m_disabledOwnedWindows);
    if (const HWND capture = GetCapture(); capture && GetAncestor(capture, GA_ROOTOWNER) == window.m_hwnd) {
        ReleaseCapture();
    }
    const std::wstring title = window.m_title + L" | " + status;
    SetWindowTextW(window.m_hwnd, title.c_str());
    Pump();
}

Window::LoadingScope::~LoadingScope()
{
    if (!m_window) {
        return;
    }
    s_nextLoadingPoll = {};
    Pump();
    if (HWND panel = std::exchange(m_window->m_loadingPanel, nullptr)) {
        DestroyWindow(panel);
    }
    for (HWND hwnd : m_disabledOwnedWindows)
        if (IsWindow(hwnd)) {
            EnableWindow(hwnd, TRUE);
        }
    input::Input::ResetNativeState();
    s_loadingWindow = nullptr;
    SetWindowTextW(m_window->m_hwnd, m_window->m_title.c_str());
    if (std::exchange(m_window->m_closeAfterLoading, false)) {
        PostMessageW(m_window->m_hwnd, WM_CLOSE, 0, 0);
    }
}

void Window::LoadingScope::Pump()
{
    (void)Window::PollLoadingEvents();
}

bool Window::IsLoading() const
{
    return s_loadingWindow == this;
}

namespace {

/// @brief 読み込み中でも Dispatch して処理を続けるメッセージか。
bool IsLoadingDispatchMessage(UINT message)
{
    switch (message) {
    case WM_PAINT:
    case WM_NCPAINT:
    case WM_NCMOUSEMOVE:
    case WM_NCMOUSELEAVE:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONUP:
    case WM_NCLBUTTONDBLCLK:
    case WM_SYSCOMMAND:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_KEYUP:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_XBUTTONUP:
    case WM_INPUT:
    case WM_CLOSE:
        return true;
    default:
        return false;
    }
}

/// @brief 読み込み中に溜まったメッセージを上限つきで取り出し、許可したものだけ Dispatch する。
/// @return WM_QUIT を受け取ったら true。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-peekmessagew PeekMessageW は送信済みのメッセージも処理する。
bool PumpLoadingMessages(HWND hwnd)
{
    MSG msg{};
    for (int count = 0; count < 64 && PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE); ++count) {
        if (msg.message == WM_QUIT) {
            return true;
        }
        if (IsLoadingDispatchMessage(msg.message)) {
            DispatchMessageW(&msg);
        }
    }
    return false;
}

/// @brief 表示開始時刻を過ぎていて見える状態なら、読み込み中パネルを作って位置を合わせる。
void ShowLoadingPanelIfDue(HWND owner, HWND& panel, const std::wstring& status,
    std::chrono::steady_clock::time_point now)
{
    if (now >= s_showLoadingPanelAfter && IsWindowVisible(owner) && !IsIconic(owner)) {
        if (!panel) {
            panel = CreateLoadingPanel(owner, status);
        }
        if (panel) {
            UpdateLoadingPanel(panel, owner);
        }
    }
}

} // namespace

bool Window::PollLoadingEvents()
{
    Window* const window = s_loadingWindow;
    if (!window) {
        return false;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < s_nextLoadingPoll) {
        return false;
    }
    s_nextLoadingPoll = now + std::chrono::milliseconds(16);

    if (PumpLoadingMessages(window->m_hwnd)) {
        window->m_shouldClose = true;
        return true;
    }
    if (!window->m_startup.Pending()) {
        ShowLoadingPanelIfDue(window->m_hwnd, window->m_loadingPanel, window->m_loadingStatus, now);
    }
    return true;
}

void Window::PollEvents()
{
    if (m_startup.Cancelled()) {
        m_shouldClose = true;
    }
    m_startup.Collect();
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        if (msg.message == WM_QUIT) {
            m_shouldClose = true;
        }

        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (std::exchange(m_resizeAfterLoading, false) && m_resizeCallback
        && !m_shouldClose && IsWindow(m_hwnd) && !IsIconic(m_hwnd)) {
        m_resizeCallback(m_width, m_height);
    }
}

namespace {

/// @brief ImGui フックが消費した場合も実行する、カーソルとウィンドウ状態の安全処理。
void TrackCursorLifecycle(HWND hwnd, UINT msg, WPARAM wParam)
{
    if (msg == WM_ACTIVATEAPP) {
        Cursor::SetWindowActive(wParam != FALSE);
        if (wParam == FALSE && GetCapture() == hwnd) {
            ReleaseCapture();
        }
    } else if (msg == WM_ENTERSIZEMOVE) {
        Cursor::ReleaseGameInput(CursorSuspendReason::WINDOW_MOVING);
    } else if (msg == WM_SIZE && wParam == SIZE_MINIMIZED) {
        Cursor::ReleaseGameInput(CursorSuspendReason::TARGET_UNAVAILABLE);
    } else if (msg == WM_CLOSE || msg == WM_DESTROY) {
        Cursor::ResetForEditor();
    } else if (msg == WM_DISPLAYCHANGE) {
        s_monitorModes = {};
    }
}

/// @brief 読み込み中も通常の処理へ流すメッセージか。
bool IsLoadingPassthroughMessage(UINT msg)
{
    switch (msg) {
    case WM_ACTIVATEAPP:
    case WM_SIZE:
    case WM_MOVE:
    case WM_DPICHANGED:
    case WM_DESTROY:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
    case WM_XBUTTONUP:
        return true;
    default:
        return false;
    }
}

/// @brief 読み込み中のメッセージを絞る。
/// @return 結果を返して処理を終えるなら値を、通常の処理へ進むなら nullopt。
std::optional<LRESULT> FilterLoadingMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    bool& closeAfterLoading)
{
    switch (msg) {
    case WM_CLOSE:
        closeAfterLoading = true;
        return 0;
    case WM_COMMAND:
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xFFF0) == SC_KEYMENU || (wParam & 0xFFF0) == SC_MOUSEMENU) {
            return 0;
        }
        return std::nullopt;
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        if (wParam == HTMENU || wParam == HTSYSMENU) {
            return 0;
        }
        return std::nullopt;
    default:
        if (IsLoadingPassthroughMessage(msg)) {
            return std::nullopt;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

/// @brief DPI の異なるモニターへ移動した / 表示スケールが変更されたときにウィンドウ寸法を合わせる。
LRESULT HandleDpiChanged(HWND hwnd, LPARAM lParam)
{
    // PER_MONITOR_AWARE_V2 は非クライアント領域の再スケールのみ OS が自動処理するため、
    // ウィンドウ本体の寸法を新 DPI へ合わせるのはアプリの責務 (放置すると移動先モニターで
    // 全体が相対的に小さく/大きくなる)。lParam は OS 算出の推奨矩形 (新 DPI・フレーム込み)。
    const auto* suggested = std::bit_cast<const RECT*>(lParam);
    if (!suggested) {
        return 0;
    }

    SetWindowPos(hwnd, nullptr,
                 suggested->left, suggested->top,
                 suggested->right - suggested->left,
                 suggested->bottom - suggested->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    // クライアント寸法が変われば SetWindowPos から WM_SIZE が届き Application 側でスワップ
    // チェーンを再構築するため、直接 Resize は呼ばず WM_SIZE に任せる。ImGui のフォント/
    // スタイル倍率 (EditorTheme::SetUiScale) はユーザー明示設定なので DPI 変更で上書きしない。
    return 0;
}

/// @brief キー・文字・マウスのメッセージを Input へ渡す。
/// @return 処理したなら結果を、対象外なら nullopt。
std::optional<LRESULT> HandleInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg) {
    case WM_CHAR: {
        const auto keyFlags = static_cast<std::uintptr_t>(lParam);
        const auto scanCode = static_cast<UINT>((keyFlags >> 16) & 0xFFu)
            | ((keyFlags & (std::uintptr_t{1} << 24)) ? 0xE000u : 0u);
        fbzz::input::Input::HandleTextInput(static_cast<wchar_t>(wParam),
            MapVirtualKeyW(scanCode, MAPVK_VSC_TO_VK_EX));
        return 0;
    }

    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        fbzz::input::Input::HandleKeyMessage(msg, wParam);
        return 0;

    case WM_MOUSEMOVE:
        fbzz::input::Input::HandleMouseMove(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
        // ウィンドウ外でもマウスイベントを受け取る
        SetCapture(hwnd);
        fbzz::input::Input::HandleMouseButton(msg);
        return 0;

    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP:
        ReleaseCapture();
        fbzz::input::Input::HandleMouseButton(msg);
        return 0;

    case WM_MOUSEWHEEL:
    {
        float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / WHEEL_DELTA;
        fbzz::input::Input::HandleMouseScroll(delta);
        return 0;
    }
    default:
        return std::nullopt;
    }
}

/// @brief WM_INPUT の前景パケットを読み、DefWindowProc で解放する。読み込み中は読まない。
/// @see https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-input 前景パケットを処理した後の DefWindowProc による解放。
LRESULT HandleRawInputMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, bool loading)
{
    if (!loading && GET_RAWINPUT_CODE_WPARAM(wParam) == RIM_INPUT) {
        ReadRelativeMouse(lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

/// @brief 子ウィンドウから親へ転送された場合や非クライアント領域では既定のカーソルを保ち、クライアント領域のカーソルだけ設定する。
/// @return クライアント領域のカーソルを設定したら true。
/// @see https://learn.microsoft.com/en-us/windows/win32/menurc/wm-setcursor 対象 HWND、ヒットテスト、親への転送。
bool TrySetClientCursor(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    return msg == WM_SETCURSOR && LOWORD(lParam) == HTCLIENT && std::bit_cast<HWND>(wParam) == hwnd
        && cursor_detail::TrySetWindowClientCursor(hwnd);
}

/// @brief WM_SIZE のクライアント寸法を記録し、読み込み中でなければリサイズ通知を呼ぶ。
template<class ResizeCallbackT>
void ApplyClientResize(LPARAM lParam, bool loading, uint32_t& width, uint32_t& height,
    bool& resizeAfterLoading, const ResizeCallbackT& callback)
{
    const uint32_t w = LOWORD(lParam);
    const uint32_t h = HIWORD(lParam);
    if (w == 0 || h == 0) {
        return;
    }
    width  = w;
    height = h;
    if (loading) {
        resizeAfterLoading = true;
    }
    else if (callback) {
        resizeAfterLoading = false;
        callback(w, h);
    }
    // 拘束中はクライアント矩形が変わった時点で拘束範囲も古くなる。
    fbzz::core::Cursor::ApplyLock();
}

} // namespace

LRESULT CALLBACK Window::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE)
    {
        auto* cs = std::bit_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, std::bit_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    auto* window = std::bit_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    const bool loading = window && window->IsLoading();

    // 起動中に遮蔽の判定で窓を先に見せる場合だけ背景を黒くする。通常描画の更新時は消去しない。
    if (msg == WM_ERASEBKGND && window && window->m_startup.Pending()) {
        RECT area{};
        GetClientRect(hwnd, &area);
        FillRect(std::bit_cast<HDC>(wParam), &area, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }

    if (msg == WM_INPUT) {
        return HandleRawInputMessage(hwnd, msg, wParam, lParam, loading);
    }

    // ImGui フックがウィンドウメッセージを消費した場合も、安全のためのライフサイクル処理は実行する。
    TrackCursorLifecycle(hwnd, msg, wParam);

    if (loading) {
        if (const auto result = FilterLoadingMessage(hwnd, msg, wParam, lParam, window->m_closeAfterLoading)) {
            return *result;
        }
    }

    // 登録済みフック (ImGui 等) に先にメッセージを渡す
    if (window && window->m_wndProcHook && (!loading || (msg != WM_SIZE && msg != WM_DPICHANGED)))
        if (window->m_wndProcHook(hwnd, msg, wParam, lParam)) {
            return true;
        }

    if (TrySetClientCursor(hwnd, msg, wParam, lParam)) {
        return TRUE;
    }

    switch (msg)
    {
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    case WM_SIZE:
    {
        if (window) {
            ApplyClientResize(lParam, loading, window->m_width, window->m_height,
                window->m_resizeAfterLoading, window->m_resizeCallback);
        }
        return 0;
    }

    // 拘束範囲はスクリーン座標なので、寸法が同じでも «動いた» だけで古くなる。
    case WM_MOVE:
        fbzz::core::Cursor::ApplyLock();
        return 0;

    // ClipCursor はフォアグラウンドが変わると OS 側で外れ、ShowCursor(FALSE) は復帰時に
    // 戻す責任がこちらに残る。要求状態は Cursor が持ち «いま OS へ効かせてよいか» だけを
    // ここから渡す。無いと Alt+Tab の出入りで拘束/表示状態が復活しない。
    case WM_ACTIVATEAPP:
        return 0;

    case WM_DPICHANGED:
        return HandleDpiChanged(hwnd, lParam);

    default:
        if (const auto result = HandleInputMessage(hwnd, msg, wParam, lParam)) {
            return *result;
        }
        break;
    }
    // エクスプローラーからのファイルドロップは OLE の IDropTarget (FileDropTarget) で扱う。
    // WM_DROPFILES は使わない (ドラッグ中の位置が取れずハイライトできないため)。

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
