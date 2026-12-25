/// @file    Velocity.hlsl
/// @brief   同じ被覆で速度と前フレーム深度を出力する。
/// @author  Hasegawa Jin
/// @date    2026-08-25
#define FBZZ_OBJECT_CONSTANTS
#include "Common/VelocityObjectConstants.hlsli"

#include "Common/Constants.hlsli"
#include "Common/Space.hlsli"
#include "Platform/Backend.hlsli"
#include "Common/BindlessIndices.hlsli"
#include "Common/ObjectInstance.hlsli"
#include "Rendering/LeafWind.hlsli"
#include "Rendering/LodDither.hlsli"
#include "Motion/VelocityScene.hlsli"

#ifdef FBZZ_VELOCITY_ALPHA
FBZZ_TEX2D(velocityAlbedo, TEX_ALBEDO_SLOT);
SamplerState velocitySampler : register(SAMPLER_DEFAULT);
#endif

struct VelocityVSInput
{
    float3 position : POSITION;
    float3 normal   : NORMAL;
    float3 tangent  : TANGENT;
    float2 uv       : TEXCOORD;
};

struct VelocityPSInput
{
    float4 svPosition : SV_POSITION;
    /// @note クリップ座標を補間して PS で w 除算する。
    /// @note svPosition から求めないか: SV_POSITION は PS ではスクリーン座標へ変換済みで、
    /// @note 前フレームぶんは持てない。両方を同じ扱いにしないと片方だけ歪む。
    float4 currClip   : TEXCOORD0;
    float4 prevClip   : TEXCOORD1;
#ifdef FBZZ_VELOCITY_ALPHA
    float2 uv : TEXCOORD2;
#endif
#ifdef FBZZ_INSTANCE_LOD_FADE
    nointerpolation float lodFade : LODFADE; ///< @note PSInput::lodFade と同じ。
#endif
};

/// @brief 本体。入口だけが変種ごとに違い、変換そのものは 1 か所に置く。
VelocityPSInput VelocityVS(VelocityVSInput v, float4x4 objectWorld, float4x4 objectPrevWorld)
{
    VelocityPSInput o;
#ifdef FBZZ_VELOCITY_ALPHA
    o.uv=v.uv*uvTiling+uvOffset;
#endif
    const float4 localPos = float4(v.position, 1.0f);
    const float4 currWorld = mul(float4(FbzzLeafWind(v.position, v.uv, objectWorld, time), 1), objectWorld);
    const float4 prevWorldPos = mul(float4(FbzzLeafWind(v.position, v.uv, objectPrevWorld, customParameters.x), 1), objectPrevWorld);

    o.currClip   = mul(currWorld, viewProjection);
    o.prevClip   = mul(prevWorldPos, prevViewProjection);
    o.svPosition = o.currClip;
    o.currClip.xy -= float2(taaJitterX, taaJitterY) * o.currClip.w;
    return o;
}

#ifdef FBZZ_INSTANCED
/// @note 2 枠目を prevWorld として読む。@see Docs/design/gpu-instancing.md
VelocityPSInput VSMain(VelocityVSInput v, uint instanceId : SV_InstanceID)
{
    VelocityPSInput o = VelocityVS(v, FbzzObjectInstanceMotion(instanceId).world,
                                      FbzzObjectInstanceMotion(instanceId).prevWorld);
#ifdef FBZZ_INSTANCE_LOD_FADE
    o.lodFade = FbzzObjectInstanceLodFade(instanceId);
#endif
    return o;
}
#else
VelocityPSInput VSMain(VelocityVSInput v)
{
    return VelocityVS(v, world, prevWorld);
}
#endif

float4 PSMain(VelocityPSInput p) : SV_Target0
{
    /// @note 本描画が LOD の入れ替えで捨てた画素には、速度も書かない。書くと、見えている面の履歴を別の LOD の動きで引く。
    ApplyLodDither(p.svPosition.xy, FBZZ_LOD_DITHER(p));
    DiscardIfOccludedByScene(p.svPosition);
#ifdef FBZZ_VELOCITY_ALPHA
    clip(albedo.a*((textureMask&1u)!=0 ? velocityAlbedo.Sample(velocitySampler,p.uv).a : 1.0f)-alphaCutoff);
#endif
    /// @note w が 0 近傍の頂点はカメラ平面上にあり UV が定義できない。速度 0 として扱う。
    if (abs(p.currClip.w) < 1.0e-6f || abs(p.prevClip.w) < 1.0e-6f)
        return float4(0.0f, 0.0f, 1.0f, 0.0f);

    const float2 currUv = NdcToUv(p.currClip.xy / p.currClip.w);
    const float2 prevUv = NdcToUv(p.prevClip.xy / p.prevClip.w);
    /// @note A は前フレームの NDC 深度。奥行き移動も TAA の履歴検証へ渡す。
    return float4(currUv - prevUv, 1.0f, p.prevClip.z / p.prevClip.w);
}
