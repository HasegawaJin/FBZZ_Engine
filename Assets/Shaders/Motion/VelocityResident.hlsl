/// @file    VelocityResident.hlsl
/// @brief   常駐する元データの行と、ビューごとの可視インスタンス ID を読む。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#define FBZZ_INSTANCED 1
#define FBZZ_RESIDENT_INSTANCES 1
#define FBZZ_INSTANCE_LOD_FADE 1
#define FBZZ_VELOCITY_ALPHA 1
#include "Motion/Velocity.hlsl"
