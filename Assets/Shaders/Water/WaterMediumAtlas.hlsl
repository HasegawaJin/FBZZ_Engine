/// @file    WaterMediumAtlas.hlsl
/// @brief   共有の水面高さ・物理深度・波のヤコビアンを、ビューアトラスへ取り込む。
/// @author  Hasegawa Jin
/// @date    2026-10-09
#include "Common/Binding.hlsli"
#define PSMain WaterLitPSMain
#define FBZZ_WATER_MEDIUM_CAPTURE 1
#include "Water/Water.hlsl"
#undef FBZZ_WATER_MEDIUM_CAPTURE
#undef PSMain

/// @note x = テーブルの所有者の添字 + 1。y = 地形を標本化しない列の、物理的な最大深度。
cbuffer WaterMediumCaptureConstants : register(FBZZ_REGISTER(b, CB_WATER_MEDIUM_CAPTURE_SLOT))
{
    float4 g_waterMediumCapture;
}

/// @brief Store geometry-relative height to retain sub-meter waves at large world coordinates.
float4 PSMain(WaterPSInput p) : SV_Target0
{
    float depth = max(g_waterMediumCapture.y, 0.0f);
    if (p.splineSurface.w > 0.5f)
    {
        depth = max(p.splineSurface.x, 0.0f);
    }
    else if (g_terrainInfoParams.x > 0.5f)
    {
        const float2 terrain = SampleWaterTerrainDepth(WaterTerrainUvAtWorldXZ(p.worldPos.xz));
        /// @note 地形はワールド空間に固定されている。波の変位が変えるのは、水柱の深さであり、底ではない。
        if (terrain.x > 1.0e-4f) depth = max(terrain.y + p.worldPos.y - p.baseWorldY, 0.0f);
    }
    return float4(p.relativeSurfaceY, depth, p.waveJacobian, max(g_waterMediumCapture.x, 0.0f));
}
