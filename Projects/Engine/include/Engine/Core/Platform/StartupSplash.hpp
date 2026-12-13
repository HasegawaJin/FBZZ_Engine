/// @file    StartupSplash.hpp
/// @brief   描画デバイスの準備中も独立して更新する起動画面。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Engine/Core/Platform/SplashSettings.hpp>
#include <filesystem>
#include <memory>
#include <string>

struct HWND__;

namespace fbzz::core {
/// @brief 主ウィンドウと同じ寿命を上限に、起動専用スレッドを所有する。
class StartupSplash final {
public:
    struct Config {
        SplashSettings settings; ///< 起動時に確定した設定のコピー。
        std::filesystem::path projectRoot; ///< 画像原本の基準ディレクトリ。
        std::wstring title; ///< ゲーム名またはプロジェクト名。
        bool editor = false; ///< エディター用に小型の進捗画面を使う。
        bool editorPlay = false; ///< エディターからの実行では待ち時間とエラーダイアログを省く。
    };

    FBZZ_ENGINE_API StartupSplash();
    FBZZ_ENGINE_API ~StartupSplash();
    StartupSplash(const StartupSplash&) = delete;
    StartupSplash& operator=(const StartupSplash&) = delete;

    /// @brief 製品版とエディターの Play で共通のゲーム用設定を作る。
    [[nodiscard]] FBZZ_ENGINE_API static Config Game(const SplashSettings& settings,
        const std::filesystem::path& projectRoot, const std::wstring& title, bool editorPlay);
    /// @brief 編集中の設定を独立した小窓で確認する。無効または作成できない場合は false。
    [[nodiscard]] FBZZ_ENGINE_API static bool Preview(const SplashSettings& settings,
        const std::filesystem::path& projectRoot, const std::wstring& gameTitle);
    /// @brief エディター終了前にプレビューのスレッドを回収する。
    static void ClosePreview();

    /// @brief 非表示の主ウィンドウに合わせて起動表示を開始する。主ウィンドウは Stop まで借用。
    void Begin(HWND__* mainWindow, const Config& config, bool activate);
    /// @brief 起動処理の節目の表示名と進捗 [0, 1] を更新する。起動後は何もしない。
    FBZZ_ENGINE_API void Report(const std::wstring& status, float progress);
    /// @brief 起動表示が通常画面の提出を待っているか。
    [[nodiscard]] bool Pending() const { return m_pending; }
    /// @brief 初回の画面を表示する前に初期化エラーが発生したか。
    [[nodiscard]] bool Failed() const { return m_failed; }
    /// @brief 起動中に終了を要求されたか。
    [[nodiscard]] bool Cancelled() const;
    /// @brief 遮蔽中は窓を先に出し、描画成功後だけフェードを始める。
    void Reveal(bool presented);
    /// @brief 起動表示を閉じて失敗の理由を伝える。無人実行時はログのみ。
    FBZZ_ENGINE_API void Fail(const std::wstring& reason);
    /// @brief 閉じた画面のスレッドを通常フレームから回収する。
    void Collect();
    /// @brief 起動の中断・終了時に描画スレッドを必ず回収する。
    void Stop();

private:
    struct State;
    std::unique_ptr<State> m_state; ///< 起動表示専用の入力・同期とスレッド。
    bool m_pending = false; ///< 主ウィンドウの最初の通常描画を待っている。
    bool m_failed = false; ///< 起動に失敗したことをプロセスの終了コードへ伝える。
};
} // namespace fbzz::core
