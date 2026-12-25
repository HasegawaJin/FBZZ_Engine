/// @file    DebugDrawOccluded.hlsl
/// @brief   デバッグ線を、シーンの物に隠れた部分だけ薄くして描く。
/// @author  Hasegawa Jin
/// @date    2026-12-23
/// @note 頂点は DebugDraw.hlsl と同じ。描き先はトーンマップ後で深度を持たないため、シーンの深度をテクスチャで読んで比べる。

#include "Common/Binding.hlsli"
#include "Common/BindlessIndices.hlsli"

/// @note b0 だが CameraConstants ではない。DebugDraw.cpp の DebugOcclusionCB と同じ並び。
cbuffer DebugDrawOccludedConstants : register(CB_CAMERA) {
    float4x4 viewProjection;
    float4 occlusion; ///< @note xy = 描き先の大きさの逆数 [1/px]、z = 隠れた部分の不透明度の倍率、w = 未使用
};

FBZZ_TEX2D_T(float, texSceneDepth, TEX_DEPTH_SLOT);

/// @note 表面に重なる線を «隠れた» と判定しないための余裕。Reversed-Z の深度は距離にほぼ反比例するので、割合で持つと距離によらず同じ厚みになる。
static const float kDepthTolerance = 0.004f;

struct VSInput {
    float3 position : POSITION;
    float4 color    : COLOR;
};

struct PSInput {
    float4 position : SV_POSITION;
    float4 color    : COLOR;
};

PSInput VSMain(VSInput input) {
    PSInput output;
    output.position = mul(float4(input.position, 1.0f), viewProjection);
    output.color    = input.color;
    return output;
}

float4 PSMain(PSInput input) : SV_TARGET {
    uint depthWidth = 0;
    uint depthHeight = 0;
    texSceneDepth.GetDimensions(depthWidth, depthHeight);
    const int2 lastPixel = int2(depthWidth, depthHeight) - 1;
    /// @note 描画スケールで描き先と深度の大きさが違うことがあるため、画素番号ではなく割合で写す。
    const float2 depthPosition = input.position.xy * occlusion.xy * float2(depthWidth, depthHeight);
    const int2 base = int2(floor(depthPosition - 0.5f));

    /// @note 深度は TAA で 1 画素未満ずれる。周りの 4 画素で最も奥 (Reversed-Z なので最小) と比べ、物の縁で線がちらつくのを防ぐ。
    float sceneDepth = 1.0f;
    [unroll]
    for (int corner = 0; corner < 4; ++corner) {
        const int2 pixel = clamp(base + int2(corner & 1, corner >> 1), int2(0, 0), lastPixel);
        sceneDepth = min(sceneDepth, texSceneDepth.Load(int3(pixel, 0)));
    }

    const bool hidden = input.position.z < sceneDepth * (1.0f - kDepthTolerance);
    return float4(input.color.rgb, input.color.a * (hidden ? occlusion.z : 1.0f));
}
