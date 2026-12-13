/// @file    SplashSettings.hpp
/// @brief   レンダラー生成前から利用できる起動画面の設定。
/// @author  Hasegawa Jin
/// @date    2026-12-12
#pragma once
#include <Engine/Api.hpp>
#include <cstdint>
#include <string>

namespace fbzz::core {

/// @brief ゲーム起動中に表示する読み込み表示の種類。
enum class SplashIndicator {
    NONE,    ///< 表示なし。
    SPINNER, ///< 回転するインジケーター。
    BAR,     ///< 横長のバー。
};

/// @brief Standalone の起動画面。画像はアセット索引の用意より前に原本から直接読み込む。
struct SplashSettings {
    static constexpr float MAX_MINIMUM_DURATION = 30.0f; ///< 最低表示時間に指定できる上限 [秒]。
    static constexpr float MAX_FADE_DURATION = 5.0f; ///< フェード時間に指定できる上限 [秒]。

    bool enabled = true; ///< 起動画面を表示するか。
    std::string backgroundColor = "#0B0E13"; ///< 背景色。sRGB の #RRGGBB。
    std::string backgroundImage; ///< 背景画像のプロジェクト相対パス。空なら背景色だけを使う。
    std::string logo; ///< ロゴ画像のプロジェクト相対パス。空なら画像なし。
    bool showEngineLogo = false; ///< エンジンのロゴを併記するか。
    SplashIndicator indicator = SplashIndicator::SPINNER; ///< 読み込み中の表示形式。
    float minimumDuration = 0.0f; ///< 起動画面の最低表示時間 [秒]。0 なら起動後の待機なし。
    float fadeDuration = 0.25f; ///< フェード時間 [秒]。0 なら即時に切り替える。

    /// @brief 起動画面に使えるプロジェクト相対パスか、ファイルを開かずに調べる。
    /// @param[in] path UTF-8 の画像パス。未指定を表す空文字列も有効。
    /// @return 空か、親階層への移動を含まない Assets 配下の通常画像なら true。
    [[nodiscard]] FBZZ_ENGINE_API static bool IsValidImagePath(const std::string& path);

    /// @brief 背景色を 0xRRGGBB で返す。不正な書式なら既定の背景色を返す。
    [[nodiscard]] FBZZ_ENGINE_API std::uint32_t BackgroundRgb() const;
};

} // namespace fbzz::core
