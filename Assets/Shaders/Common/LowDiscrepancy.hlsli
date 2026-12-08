/// @file    LowDiscrepancy.hlsli
/// @brief   準モンテカルロ積分に使う低差異列 (Hammersley)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note IBL/IBLCommon.hlsli (環境マップのプレフィルタ) と PostProcess/AmbientOcclusion/BRDFIntegration.cs.hlsl (BRDF LUT ベイク) が共有する。
/// @see https://holger.dammertz.org/stuff/notes_HammersleyOnHemisphere.html Dammertz, Hammersley Points on the Hemisphere
#ifndef LOW_DISCREPANCY_HLSLI
#define LOW_DISCREPANCY_HLSLI

/// @brief Hammersley 低差異列の i 番目の点を [0,1)^2 で返す。
/// @param i サンプルインデックス [0, N)。
/// @param N 総サンプル数。
/// @return x = i / N、y = Van der Corput 基数 2 列 (ビット反転)。
float2 Hammersley(uint i, uint N)
{
    uint bits = i;
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    float vdc = float(bits) * 2.3283064365386963e-10f; // 1 / 2^32
    return float2(float(i) / float(N), vdc);
}

#endif ///< @note LOW_DISCREPANCY_HLSLI
