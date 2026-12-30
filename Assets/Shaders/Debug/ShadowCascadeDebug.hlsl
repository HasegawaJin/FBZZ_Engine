/// @file    ShadowCascadeDebug.hlsl
/// @brief   不透明物を描き終えた色へ、画素ごとに使う影のカスケードの色を掛ける
/// @author  Hasegawa Jin
/// @date    2026-12-30
/// @note PSO: postproc (フルスクリーン三角形, ブレンドなし)
///
/// @note 位置は深度から復元する。材質のシェーダーに頼らないので、Forward・Deferred・利用者の材質のどれで描いた面にも同じ色が付く。

#include "Common/Constants.hlsli"
#include "Common/Fullscreen.hlsli"
#include "Common/Space.hlsli"
#include "Platform/Backend.hlsli"
#include "Rendering/Shadow.hlsli"
#include "Common/BindlessIndices.hlsli"

FBZZ_TEX2D(texSource, SRV_POST_COLOR_SLOT);
FBZZ_TEX2D(texDepth, TEX_DEPTH_SLOT);

FBZZFullscreenVertex VSMain(uint id : SV_VertexID)
{
    return FBZZMakeFullscreenVertex(id);
}

float4 PSMain(FBZZFullscreenVertex p) : SV_Target0
{
    const int3 pixel = int3(p.svPosition.xy, 0);
    const float4 color = texSource.Load(pixel);
    const float depth = texDepth.Load(pixel).r;

    /// @note 何も描かれていない画素 (空) には影の範囲が無いので、色を変えない。
    if (IsFarDepth(depth)) return color;

    const float3 worldPos = ReconstructWorldPos(p.uv, depth, invViewProjection);
    return float4(color.rgb * ShadowCascadeDebugTint(worldPos), color.a);
}
