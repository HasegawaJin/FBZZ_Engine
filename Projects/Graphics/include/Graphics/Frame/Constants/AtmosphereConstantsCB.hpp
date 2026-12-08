/// @file    AtmosphereConstantsCB.hpp
/// @brief   大気散乱の定数バッファ (AtmosphereConstants)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once


namespace fbzz::renderer {


struct AtmosphereCB {
    float rayleighScattering[3];  ///< レイリー散乱の RGB 係数。
    float mieScattering; ///< 大気中の粒子によるミー散乱の係数。
    float planetRadius; ///< 大気の計算で地表とする球の半径。
    float atmosphereRadius; ///< 大気の外縁までを表す球の半径。
    float sunIntensity;  ///< 太陽光の強さ。
    float mieG; ///< ミー散乱の方向性を指定する位相関数の g。
    /// @name 月 (Phase B) ── HLSL AtmosphereConstants と一致させること (末尾追加・16byte 整列)。
    /// @{
    float moonEnabled;     ///< 0/1
    float moonSize;  ///< 月の見かけの大きさ。
    float moonBrightness;  ///< 月の明るさ。
    float starBrightness;  ///< 星の明るさ。
    float moonColor[3];  ///< 月の RGB 色。
    float _moonPad1; ///< HLSL 側の定数配置に合わせて確保する予約領域。
    /// @}
};
static_assert(sizeof(AtmosphereCB) == 64);

}
