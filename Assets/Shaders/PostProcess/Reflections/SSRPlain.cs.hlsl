/// @file    SSRPlain.cs.hlsl
/// @brief   水域もライトプローブも無いビュー用の SSR。結果は SSR.cs.hlsl と同じ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note SSR は、面が受けている環境光の反射を差し引くためだけに、水域とライトプローブの計算を持っている。どちらも無ければ、その計算ごと省ける。
/// @note 結び付けた資源を見て、パスが選ぶ。
/// @see Projects/Graphics/src/Features/PostProcess/SSRPass.cpp
#define FBZZ_NO_WATER_MEDIUM 1
#define FBZZ_NO_LIGHT_PROBES 1
#include "PostProcess/Reflections/SSR.cs.hlsl"
