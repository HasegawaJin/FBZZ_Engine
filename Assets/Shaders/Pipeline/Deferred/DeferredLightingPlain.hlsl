/// @file    DeferredLightingPlain.hlsl
/// @brief   水域もライトプローブも無く、光源を標本で間引かないビュー用の Deferred ライティング。色は DeferredLighting.hlsl と同じ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note どれも使わないビューで DeferredLighting.hlsl を使うと、呼ばれない計算のためにこのシェーダーの 2 倍以上の時間がかかる。結び付けた資源と光源の渡し方を見て、パスが選ぶ。
/// @see Projects/Graphics/src/Features/Geometry/DeferredLightingPass.cpp
#define FBZZ_NO_WATER_MEDIUM 1
#define FBZZ_NO_LIGHT_PROBES 1
#define FBZZ_NO_MANY_LIGHTS 1
#include "Pipeline/Deferred/DeferredLighting.hlsl"
