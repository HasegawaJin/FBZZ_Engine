/// @file    SplashPainter.hpp
/// @brief   起動画面の描画と、画面サイズごとの画像キャッシュ。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Engine/Api.hpp>
#include <filesystem>
#include <memory>
#include <string>

struct HDC__;

namespace fbzz::core {
struct SplashSettings;

/// @brief レンダラーが利用できる前の表示を、起動画面のスレッドだけで合成する。
class SplashPainter {
public:
    /// @brief 画像の読み込みに必要な情報を複製する。
    /// @param[in] settings Standalone 用の表示設定。
    /// @param[in] projectRoot 画像の相対パスの基準となる絶対パス。
    /// @param[in] editor true ならエディター専用の画面を描く。
    /// @param[in] projectName 起動プロジェクトの表示名。
    FBZZ_ENGINE_API SplashPainter(const SplashSettings& settings, const std::filesystem::path& projectRoot,
                  bool editor, const std::wstring& projectName);
    FBZZ_ENGINE_API ~SplashPainter();
    SplashPainter(const SplashPainter&) = delete;
    SplashPainter& operator=(const SplashPainter&) = delete;

    /// @brief 背景とロゴを再利用し、変化した部分を更新して一括転送する。
    /// @param[in] dc 描画先のデバイスコンテキスト。呼び出し側が所有する。
    /// @param[in] width クライアント領域の幅 [px]。
    /// @param[in] height クライアント領域の高さ [px]。
    /// @param[in] status エディターに表示する現在の処理。
    /// @param[in] progress 初期化段階から計算した進捗率 [0, 1]。
    /// @param[in] elapsedSeconds 表示開始からの経過時間 [秒]。
    /// @pre 呼び出しスレッドで COM を初期化済みであること。
    FBZZ_ENGINE_API void Paint(HDC__* dc, int width, int height, const std::wstring& status, float progress, float elapsedSeconds);

private:
    struct State;
    std::unique_ptr<State> m_state; ///< 起動画面専用スレッドに閉じる GDI 資源と設定。
};

} // namespace fbzz::core
