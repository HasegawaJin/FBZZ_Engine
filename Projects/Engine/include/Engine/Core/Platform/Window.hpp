/// @file    Window.hpp
/// @brief   Win32 ウィンドウの生成・イベント処理。
/// @author  Hasegawa Jin
/// @date    2026-05-21

/// @note Renderer のリサイズ通知と ImGui の WndProc フックをつなぐ境界。
/// @note HWND は必要なバックエンドへ渡すために公開する。
#pragma once
#include <Engine/Api.hpp>
#include <Engine/Core/Platform/StartupSplash.hpp>
#include <optional>
#include <string>
#include <vector>
#include <cstdint>
#include <functional>
#include <utility>
#include <memory>

struct HWND__;

/// @note COM の IDropTarget は `<oleidl.h>` で定義される。ヘッダに OLE 依存を波及させないよう前方宣言に留める。
struct IDropTarget;

namespace fbzz::core
{
/// @brief ウィンドウの表示形態。
/// @note 排他フルスクリーン (DXGI SetFullscreenState) はスワップチェーンの作り直しとデバイスロスト処理を DX11/DX12 両方へ要求するが、得られる「モニター解像度を変える」効果は描画スケールで代替できるため持たない。ボーダーレスなら Alt+Tab も壊れない。
enum class WindowMode : uint8_t {
    Windowed,
    BorderlessFullscreen,
};

class Window
{
public:
    FBZZ_ENGINE_API Window();
    FBZZ_ENGINE_API ~Window();
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

        struct Config
        {
            std::wstring title      = L"FBZZ Engine"; ///< ウィンドウのタイトル文字列。
            uint32_t     width      = 1920; ///< クライアント領域の幅 [px]。
            uint32_t     height     = 1080; ///< クライアント領域の高さ [px]。
            bool         fullscreen = false; ///< Standalone モードでフルスクリーン起動時に true。エディタは常に false (ウィンドウモード)。
            bool         hidden = false; ///< 起動表示と主画面の両方を出さずに処理する。
            std::optional<StartupSplash::Config> startup; ///< 指定時は最初の通常フレームまで主画面を隠す。
        };

        FBZZ_ENGINE_API bool Initialize(const Config& config);
        FBZZ_ENGINE_API void Shutdown();
        /// @brief 起動の進捗を伝える。通常のシーン切り替えとは独立に扱う。
        StartupSplash& Startup() { return m_startup; }

        /// @brief OS のタイトルバー文字列を実行時に差し替える。
        /// @note 起動後にシーン名や描画バックエンド (DirectX 11/12) を反映させたい上位が、生の Win32 (SetWindowTextW) を直接叩かずに済むよう Window 抽象へ集約する。
        FBZZ_ENGINE_API void SetTitle(const std::wstring& title);

        /// @brief メッセージポンプ。WM_QUIT を受け取ったら ShouldClose() が true になる。
        FBZZ_ENGINE_API void PollEvents();

        /// @brief 所有スレッド上で長い編集操作を行う間、OS のウィンドウ操作を処理する。
        /// @note 編集入力を抑止し、終了要求と Renderer へのリサイズ通知は通常のポンプへ延期する。
        class LoadingScope {
        public:
            FBZZ_ENGINE_API LoadingScope(Window& window, const std::wstring& status);
            FBZZ_ENGINE_API ~LoadingScope();
            LoadingScope(const LoadingScope&) = delete;
            LoadingScope& operator=(const LoadingScope&) = delete;
            FBZZ_ENGINE_API static void Pump();

        private:
            Window* m_window = nullptr; ///< 対象のウィンドウ。デストラクターで処理を戻す。
            std::vector<HWND__*> m_disabledOwnedWindows; ///< 編集入力を止めるために無効化した、所有ウィンドウの一覧。
        };

        /// @return 読み込み用のメッセージ処理を行った場合に true。
        FBZZ_ENGINE_API static bool PollLoadingEvents();
        [[nodiscard]] FBZZ_ENGINE_API bool IsLoading() const;

        bool     ShouldClose() const { return m_shouldClose; }
        HWND__*  GetHandle()   const { return m_hwnd; }
        uint32_t GetWidth()    const { return m_width; }
        uint32_t GetHeight()   const { return m_height; }

        /// @name 表示形態 (Option 画面から切り替える)
        /// @note ボーダーレス化はウィンドウスタイルの差し替えと SetWindowPos だけで済み、生じる WM_SIZE が既存の ResizeCallback 経由でスワップチェーンを合わせる。
        /// @{
        FBZZ_ENGINE_API void       SetWindowMode(WindowMode mode);
        WindowMode GetWindowMode() const { return m_windowMode; }
        /// @}

        /// @brief ウィンドウモード時のクライアント寸法を変える。
        /// @note BorderlessFullscreen 中は「次にウィンドウへ戻したときの寸法」として覚えるだけで、画面はモニター解像度のまま変わらない。
        FBZZ_ENGINE_API void SetClientSize(uint32_t width, uint32_t height);

        /// @brief ウィンドウが載っているモニターの表示領域 (物理ピクセル)。解像度ドロップダウンの上限や、フルスクリーン時の寸法予測に使う。
        FBZZ_ENGINE_API void GetMonitorSize(uint32_t& outWidth, uint32_t& outHeight) const;

        /// @brief ウィンドウが載っているモニターが対応する解像度。重複を畳んで降順で返す。
        /// @note 固定表を持つとウルトラワイドや縦置きのモニターで選べない解像度が並ぶため、OS へ問い合わせ実際に存在するモードだけを Option へ出す。
        [[nodiscard]] FBZZ_ENGINE_API std::vector<std::pair<uint32_t, uint32_t>> EnumerateResolutions() const;

        /// @brief リサイズコールバック。WM_SIZE で実クライアント寸法 (物理ピクセル) を通知する。登録するのは合成ルートである Application で、IRenderer::Resize へ橋渡しする。
        /// @note Window は描画バックエンドを知らないため、ここでは std::function に留める。
        using ResizeCallback = std::function<void(uint32_t, uint32_t)>;
        void SetResizeCallback(ResizeCallback cb) { m_resizeCallback = std::move(cb); }

        /// @brief WndProc フック (ImGui 等が登録する)。true を返すとそれ以降の処理をスキップ。
        using WndProcHook = std::function<bool(HWND__*, uint32_t, uintptr_t, intptr_t)>;
        void SetWndProcHook(WndProcHook hook) { m_wndProcHook = std::move(hook); }

        /// @brief Explorer からファイルがドロップされた時のコールバック (OLE IDropTarget::Drop)。
        /// @note OS レベルのドロップを Editor (AssetBrowser) へ橋渡しする。パスは UTF-8、x/y はクライアント座標でのドロップ位置 (ドロップ先フォルダの判定に使う)。
        using FileDropCallback =
            std::function<void(const std::vector<std::string>&, int x, int y)>;
        void SetFileDropCallback(FileDropCallback cb) { m_fileDropCallback = std::move(cb); }

        /// @brief ドラッグ中 (DragEnter/DragOver) にファイルがウィンドウ上を移動した時のコールバック。x/y はクライアント座標。
        /// @note OLE ドロップターゲットはドロップ確定前にカーソル位置を通知できるため、ドロップ先フォルダをリアルタイムでハイライトするために使う。
        using FileDragOverCallback = std::function<void(int x, int y)>;
        void SetFileDragOverCallback(FileDragOverCallback cb) { m_fileDragOverCallback = std::move(cb); }

        /// @brief ドラッグがウィンドウ外へ出た / ドロップで終わった時のコールバック (ハイライト解除用)。
        using FileDragLeaveCallback = std::function<void()>;
        void SetFileDragLeaveCallback(FileDragLeaveCallback cb) { m_fileDragLeaveCallback = std::move(cb); }

        /// @brief FileDropTarget (OLE 実装) からコールバックを叩くための内部アクセサ。
        void InvokeFileDrop(const std::vector<std::string>& paths, int x, int y) const {
            if (m_fileDropCallback && !paths.empty()) {
                m_fileDropCallback(paths, x, y);
            }
        }
        void InvokeFileDragOver(int x, int y) const {
            if (m_fileDragOverCallback) {
                m_fileDragOverCallback(x, y);
            }
        }
        void InvokeFileDragLeave() const {
            if (m_fileDragLeaveCallback) {
                m_fileDragLeaveCallback();
            }
        }

    private:
        FBZZ_ENGINE_API static intptr_t __stdcall WndProc(HWND__* hwnd, uint32_t msg,
                                        uintptr_t wParam, intptr_t lParam);

        /// @brief クライアント寸法から枠込みのウィンドウ寸法を逆算して適用する。位置は動かさない (解像度を変えるたびにウィンドウが飛ぶのを避ける)。
        FBZZ_ENGINE_API void ApplyWindowedClientSize(uint32_t width, uint32_t height);

        HWND__*  m_hwnd        = nullptr; ///< Win32 のウィンドウハンドル。Initialize 前と Shutdown 後は null。
        StartupSplash m_startup; ///< 初回の通常描画まで表示する画面とそのスレッド。
        uint32_t m_width       = 0; ///< クライアント領域の幅 [px]。
        uint32_t m_height      = 0; ///< クライアント領域の高さ [px]。
        bool     m_shouldClose = false; ///< 閉じる要求を受けたか。ShouldClose() が返す。
        bool     m_resizeAfterLoading = false; ///< 読み込み中に届いたリサイズ通知を、LoadingScope の終了後に流すための印。
        bool     m_closeAfterLoading = false; ///< 読み込み中に届いた終了要求を、LoadingScope の終了後に処理するための印。
        std::wstring m_title; ///< 現在のタイトル文字列。
        std::wstring m_loadingStatus; ///< 読み込み中パネルへ表示する状況の文字列。
        HWND__* m_loadingPanel = nullptr; ///< 読み込み中に重ねて表示するパネルのハンドル。表示していなければ null。

        WindowMode m_windowMode = WindowMode::Windowed; ///< 現在のウィンドウモード。
        /// @note WS_OVERLAPPEDWINDOW を戻すだけでは位置とサイズがフルスクリーン時のまま残り、ウィンドウへ戻した瞬間に画面いっぱいの枠付きウィンドウになるため、ボーダーレスへ入る直前のウィンドウ配置を覚える。
        struct PlacementState;
        std::unique_ptr<PlacementState> m_placement; ///< ボーダーレスへ入る直前の配置を保持する。
        bool            m_hasWindowedPlacement = false; ///< m_placement にウィンドウ時の配置を保存済みか。
        uint32_t m_windowedWidth  = 0; ///< ウィンドウモードで狙うクライアント寸法。フルスクリーン中に SetClientSize を呼ばれたら、ここへ溜めて復帰時に適用する。
        uint32_t m_windowedHeight = 0; ///< ウィンドウモードで狙うクライアント高さ [px]。m_windowedWidth と対。

        ResizeCallback        m_resizeCallback; ///< リサイズ通知のコールバック。
        WndProcHook           m_wndProcHook; ///< WndProc の前に呼ぶフック。
        FileDropCallback      m_fileDropCallback; ///< ファイルのドロップを受けるコールバック。
        FileDragOverCallback  m_fileDragOverCallback; ///< ファイルがウィンドウ上へドラッグされたときのコールバック。
        FileDragLeaveCallback m_fileDragLeaveCallback; ///< ファイルのドラッグがウィンドウから出たときのコールバック。
        IDropTarget*          m_dropTarget = nullptr; ///< OLE ドロップターゲット (RegisterDragDrop に登録)。Shutdown で Revoke + Release する。
        bool                  m_oleInitialized = false; ///< OLE を初期化済みか。Shutdown で解除する。
    };
} // namespace fbzz::core
