/// @file    Dissolve.hlsl
/// @brief   手続き的な PBR ディゾルブ。遷移の縁を発光させる。
/// @author  Hasegawa Jin
/// @date    2026-05-19

#define FBZZ_MATERIAL_CONSTANTS
#include "Common/Constants.hlsli"
#include "Rendering/DissolveNoise.hlsli"
#include "Common/Structs.hlsli"
#include "Common/MaterialVertex.hlsli"
#include "Platform/Backend.hlsli"
#include "Rendering/Lighting.hlsli"
#include "Rendering/Shadow.hlsli"
#include "Rendering/SpecularAA.hlsli"
#include "Common/BindlessIndices.hlsli"
#include "Common/MaterialTextures.hlsli"

cbuffer MaterialConstants : register(CB_MATERIAL)
{
    float4 albedo;             ///< @note RGBA のベースカラー。バイトオフセット 0。
    float  metallic;           ///< @note メタリック係数。バイトオフセット 16。
    float  roughness;          ///< @note ラフネス。バイトオフセット 20。
    float  normalStrength;     ///< @note ノーマルマップの強さ。バイトオフセット 24。
    float  occlusionStrength;  ///< @note AO の強さ。バイトオフセット 28。
    float3 emissiveColor;      ///< @note 縁の発光色。バイトオフセット 32。
    float  emissiveScale;      ///< @note 縁の発光スケール。バイトオフセット 44。
    float2 uvTiling;           ///< @note UV のタイリング。バイトオフセット 48。
    float2 uvOffset;           ///< @note UV のオフセット。バイトオフセット 56。
    float  alphaCutoff;        ///< @note ディゾルブの進行度。バイトオフセット 64。0 で見え、1 で消える。
    float3 _pad0;
    uint   textureMask;        ///< @note テクスチャの有無フラグ。バイトオフセット 80。
    float3 _pad1;

    /// @note Material::Upload がこれらのバインドレステクスチャ添字を書き込む。宣言したスロットは Inspector に出る。
    uint texAlbedoIndex;
    uint texNormalIndex;
    uint texMetallicIndex;
    uint texEmissiveIndex;
    uint texAOIndex;
};

FBZZ_TEX2D_T(float, texShadow, TEX_SHADOW_SLOT);
FBZZ_MATERIAL_TEX(texAlbedo, texAlbedoIndex);
FBZZ_MATERIAL_TEX(texNormal, texNormalIndex);
FBZZ_MATERIAL_TEX(texMetallicRough, texMetallicIndex);
FBZZ_MATERIAL_TEX(texEmissive, texEmissiveIndex);
FBZZ_MATERIAL_TEX(texAO, texAOIndex);
SamplerState           sampDefault      : register(SAMPLER_DEFAULT);
SamplerComparisonState sampShadow       : register(SAMPLER_SHADOW);

/// @note --- ノイズ -----------------------------------------------------------
/// @brief Hash a 2D lattice coordinate into [0, 1].

/// @brief Evaluate value noise with smooth interpolation between lattice values.

/// @brief Combine four value-noise octaves into the dissolve mask.

/// @note ----------------------------------------------------------------------

PSInput VSMain(VSInput v)
{
    return TransformMaterialVertex(v);
}

float4 PSMain(PSInput p) : SV_Target0
{
    float2 uv = p.uv * uvTiling + uvOffset;

    float4 albedoSample = (textureMask & (1u << 0))
        ? texAlbedo.Sample(sampDefault, uv)
        : albedo;
    float3 col   = albedoSample.rgb * albedo.rgb;
    float  alpha = albedoSample.a  * albedo.a;

    /// @note 細いマスクの帯が、ディゾルブ縁の発光を決める。
    float  mask      = DissolveMask(uv);
    float  edgeWidth = 0.06f;
    clip(mask - alphaCutoff);
    float  edgeFactor = saturate((mask - alphaCutoff) / edgeWidth);

    float3 N = normalize(p.normal);
    if (textureMask & (1u << 1))
    {
        float3 ns = texNormal.Sample(sampDefault, uv).rgb;
        float3 nm = ApplyNormalMap(ns, N, normalize(p.tangent));
        N = normalize(lerp(N, nm, normalStrength));
    }

    float met   = metallic;
    float rough = roughness;
    if (textureMask & (1u << 2))
    {
        float2 mr = texMetallicRough.Sample(sampDefault, uv).gb;
        rough = mr.x;
        met   = mr.y;
    }
    rough = FilterSpecularRoughness(N, saturate(rough));

    float ao = 1.0f;
    if (textureMask & (1u << 4))
        ao = lerp(1.0f, texAO.Sample(sampDefault, uv).r, occlusionStrength);

    float3 V      = normalize(cameraPos - p.worldPos);
    float3 L      = normalize(-lightDir);
    float  shadow = ComputeShadow(texShadow, sampShadow, p.worldPos,
                                  lightViewProjection, shadowMapTexelSize, shadowBias, N, L);
    /// @note Forward のスクリーンスペース AO と接触シャドウは、Deferred では中立値を既定にする。
    shadow *= FBZZ_ScreenContactShadow(p.svPosition.xy);
    ao *= FBZZ_ScreenAO(p.svPosition.xy);
    FBZZWaterMediumSample receiverMedium;
    const bool receiverInWater = FBZZ_QueryWaterReceiverMedium(p.worldPos, receiverMedium);
    float3 result = Lighting_PBR(p.worldPos, N, V, L, col, met, rough,
                                 lightColor, lightIntensity, shadow, ao);

    /// @note ClusteredLights は Point/Spot の供給元を、b3 の配列・構造化バッファ・クラスターリストから選ぶ。
    FBZZ_PUNCTUAL_BEGIN(p.worldPos, p.svPosition.xy, N)
        const float3 sourceTransmittance = Lighting_WaterPunctualTransmittance(
            p.worldPos, _fbzzLight, ps, receiverInWater, receiverMedium);
        result += Lighting_PBR_Direct(N, V, ps.L, col, met, saturate(rough + ps.roughnessBias),
            ps.color * sourceTransmittance, ps.intensity);
    FBZZ_PUNCTUAL_END

    float3 emissiveTex = (textureMask & (1u << 3))
        ? texEmissive.Sample(sampDefault, uv).rgb
        : float3(1.0f, 1.0f, 1.0f);
    result += emissiveTex * emissiveColor * emissiveScale;

    /// @note 縁の帯は通常の発光スケールの 2 倍。edgeFactor は帯の外で 1、カットオフで 0 になる。
    result += emissiveColor * emissiveScale * 2.0f * (1.0f - edgeFactor);

    return float4(result, alpha);
}
