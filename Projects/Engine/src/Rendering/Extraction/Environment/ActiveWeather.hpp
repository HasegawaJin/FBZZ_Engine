/// @file    ActiveWeather.hpp
/// @brief   描画に効かせる天候 (WeatherComponent) の選択。
/// @author  Hasegawa Jin
/// @date    2026-12-16
#pragma once
#include <Engine/Api.hpp>

namespace fbzz::scene {

class Scene;

/// @brief シーン全体の天候の解決結果。既定は「乾いている」。
/// @note b8 を宣言できないシェーダー (Terrain) へ値を手渡すために使う。b8 を持つシェーダーは
/// @note RenderSystem が AdvancedGraphicsCB へ書いた値をそのまま読む。
struct ActiveWeather {
    float wetness      = 0.0f; ///< 濡れの強さ。0..1。
    float darkening    = 0.0f; ///< 濡れによる暗さ。0..1。
    float puddleAmount = 0.0f; ///< 水たまりの量。0..1。
};

/// @brief シーンの並び順で最初の、有効な天候を読む。
/// @return 有効な WeatherComponent が無ければ既定値 (乾いている)。
FBZZ_ENGINE_API ActiveWeather FindActiveWeather(Scene& scene);

} // namespace fbzz::scene
