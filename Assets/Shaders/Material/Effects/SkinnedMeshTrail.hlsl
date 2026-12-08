/// @file    SkinnedMeshTrail.hlsl
/// @brief   MeshTrailComponent 用 Skinned Mesh 残像シェーダー (組み込みの既定)
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note PSO: SOLID_NOCULL または SOLID + ALPHA_BLEND + DEPTH_READ
/// @note 見た目を差し替えたいときはこれを直さず、.mat に自分の .hlsl を宣言する
/// @note (契約は Material/Effects/MeshTrailMaterial.hlsli)。ここは «何も足さない» 既定で
/// @note あり続ける ─ 直すと、材質を持たない全ての残像の絵が黙って変わる。

#define FBZZ_MESHTRAIL_SKINNED
#include "Material/Effects/MeshTrailMaterial.hlsli"

float4 PSMain(MeshTrailPSIn input) : SV_Target0
{
    return gMeshTrailTex.Sample(gSampler, input.uv) * trailColor;
}
