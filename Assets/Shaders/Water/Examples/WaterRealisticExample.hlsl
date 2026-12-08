/// @file    WaterRealisticExample.hlsl
/// @brief   水の形状を複製せず、既定の光学外観を再利用するプロジェクトの入口。
/// @author  Hasegawa Jin
/// @date    2026-10-21
/// @note 別の見た目を作るには、2 つ目の include を、プロジェクトの MaterialConstants と PSMain に置き換える。
#include "Water/WaterSurface.hlsli"
#include "Water/WaterStandardAppearance.hlsli"
