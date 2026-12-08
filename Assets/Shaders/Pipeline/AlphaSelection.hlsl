/// @file    AlphaSelection.hlsl
/// @brief   直接描画のマスク材質で、選択マスクの被覆を色パスのアルファ被覆に揃える。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#define PSMain InstanceShadowDepthPS
#include "Pipeline/Shadow/AlphaShadow.hlsl"
#undef PSMain
float4 PSMain(ShadowOutput input) : SV_TARGET { InstanceShadowDepthPS(input); return float4(1,1,1,1); }
