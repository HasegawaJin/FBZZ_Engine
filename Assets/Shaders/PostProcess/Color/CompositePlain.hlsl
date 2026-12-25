/// @file    CompositePlain.hlsl
/// @brief   水域を重ねないビュー用の最終合成。色は Composite.hlsl と同じ。
/// @author  Hasegawa Jin
/// @date    2026-12-24
/// @note 水域の光を積分する計算を省く。水域があるビューでは、パスが Composite.hlsl を選ぶ。
/// @see Projects/Graphics/src/Features/PostProcess/CompositePass.cpp
#define FBZZ_NO_WATER_MEDIUM 1
#include "PostProcess/Color/Composite.hlsl"
