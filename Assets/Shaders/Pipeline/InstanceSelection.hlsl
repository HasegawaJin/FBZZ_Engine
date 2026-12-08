/// @file    InstanceSelection.hlsl
/// @brief   集合全体の選択マスクを、常駐の変換行列とマスク材質の被覆に合わせて描く。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#define FBZZ_INSTANCED 1
#define FBZZ_RESIDENT_INSTANCES 1
#define PSMain InstanceShadowDepthPS
#include "Pipeline/Shadow/AlphaShadow.hlsl"
#undef PSMain
float4 PSMain(ShadowOutput input) : SV_TARGET
{
    InstanceShadowDepthPS(input);
    return float4(1,1,1,1);
}
