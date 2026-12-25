/// @file    GBuffer.hlsl
/// @brief   標準 PBR の表面と線形 HDR 発光を 3 枚の MRT に保持する。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note SV_Target0: albedo / roughness、SV_Target1: normal / metallic、SV_Target2: emission / Hybrid の表面マーカーとマテリアル AO を詰めたもの。

#include "Common/Constants.hlsli"
#include "Common/Structs.hlsli"
#include "Common/Skinning.hlsli"
#include "Common/Math.hlsli"
#include "Common/Space.hlsli"
#include "Common/Color.hlsli"
#include "Platform/Backend.hlsli"
#include "Rendering/SpecularAA.hlsli"
#include "Rendering/Wetness.hlsli"
#include "Rendering/LeafWetness.hlsli"
#include "Rendering/LodDither.hlsli"
#include "Rendering/ParallaxOcclusion.hlsli"
#include "Common/BindlessIndices.hlsli"
#include "Common/ObjectInstance.hlsli"
#include "Rendering/LeafWind.hlsli"
#include "Rendering/HybridGlassPolicy.hlsli"

FBZZ_TEX2D(texAlbedo, TEX_ALBEDO_SLOT);
FBZZ_TEX2D(texNormal, TEX_NORMAL_SLOT);
FBZZ_TEX2D(texMetallicRough, TEX_METALLIC_ROUGH_SLOT);
FBZZ_TEX2D(texEmissive, TEX_EMISSIVE_SLOT);
FBZZ_TEX2D(texAO, TEX_AO_SLOT);
FBZZ_TEX2D(texLeafWetness, SRV_LEAF_WETNESS_SLOT);
SamplerState sampDefault      : register(SAMPLER_DEFAULT);

/// @brief 本体。入口だけが変種ごとに違い、変換そのものは 1 か所に置く。
PSInput GBufferVS(VSInput v, float4x4 objectWorld, float4x4 objectWorldInvTranspose)
{
    PSInput o;
    float3 localNormal = v.normal;
    float3 localTangent = v.tangent;
    const float3 localPosition = FbzzLeafWindDeform(v.position, v.uv, objectWorld, time, true, localNormal, localTangent);
    float4 worldPos4 = mul(float4(localPosition, 1.0f), objectWorld);
    o.worldPos   = worldPos4.xyz;
    o.svPosition = mul(worldPos4, viewProjection);
    o.normal     = SafeNormalize(mul(localNormal, (float3x3)objectWorldInvTranspose), float3(0.0f, 1.0f, 0.0f));
    o.tangent    = SafeNormalize(mul(localTangent, (float3x3)objectWorld), float3(1.0f, 0.0f, 0.0f));
    o.uv         = v.uv;
#ifdef FBZZ_INSTANCE_LOD_FADE
    o.lodFade    = objectParams.x;
#endif
    return o;
}

#if defined(FBZZ_DEFORMED_INSTANCED)
#include "Common/DeformedInstance.hlsli"
PSInput VSMain(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer vertices = DeformedVertices(instanceId);
    const uint offset = vertexId * 60u;
    VSInput v;
    v.position = asfloat(vertices.Load3(offset));
    v.normal = asfloat(vertices.Load3(offset + 12u));
    v.tangent = asfloat(vertices.Load3(offset + 24u));
    v.uv = asfloat(vertices.Load2(offset + 36u));
    return GBufferVS(v, gDeformedInstances[instanceId].world, gDeformedInstances[instanceId].normal);
}
#elif defined(FBZZ_SKINNED)
/// @note b7 のパレットで頂点を変形してから本体へ渡す。式は SkinnedPBR.hlsl と揃えること
/// @note (ここだけ違うと «Deferred のときだけキャラの法線が違う» という形で出る)。
/// @note コンピュートスキニングが効いているときはこの変種を使わない。変形済みの頂点が
/// @note 静的メッシュと同じレイアウトで来るので、素の GBuffer.hlsl でそのまま描ける。
/// @see Docs/design/pipeline-boundary.md §3


PSInput VSMain(SkinnedVSInput v)
{
    const float4x4 skin = BlendSkinMatrix(v);

    VSInput deformed;
    deformed.position = mul(float4(v.position, 1.0f), skin).xyz;
    deformed.normal   = SafeNormalize(mul(v.normal,  (float3x3)skin), float3(0.0f, 1.0f, 0.0f));
    deformed.tangent  = SafeNormalize(mul(v.tangent, (float3x3)skin), float3(1.0f, 0.0f, 0.0f));
    deformed.uv       = v.uv;
    return GBufferVS(deformed, world, worldInvTranspose);
}
#elif defined(FBZZ_INSTANCED)
/// @note 束ねた描画。world は b1 でなく VS の t0 から引く。@see Docs/design/gpu-instancing.md
PSInput VSMain(VSInput v, uint instanceId : SV_InstanceID)
{
    PSInput o = GBufferVS(v, FbzzObjectInstance(instanceId).world,
                             FbzzObjectInstance(instanceId).worldInvTranspose);
#ifdef FBZZ_INSTANCE_LOD_FADE
    o.lodFade = FbzzObjectInstanceLodFade(instanceId);
#endif
    return o;
}
#else
PSInput VSMain(VSInput v)
{
    return GBufferVS(v, world, worldInvTranspose);
}
#endif

GBufferOut PSMain(PSInput p, bool frontFace : SV_IsFrontFace)
{
    const float3 worldPositionDx = ddx(p.worldPos);
    const float3 worldPositionDy = ddy(p.worldPos);
    const float2 baseUv = p.uv * uvTiling + uvOffset;
    const float2 uvDx = ddx(baseUv);
    const float2 uvDy = ddy(baseUv);
    ApplyLodDither(p.svPosition.xy, FBZZ_LOD_DITHER(p));

    /// @note sRGB テクスチャを線形空間にデコードしてから tint (線形) を乗算する。
    /// @note テクスチャなし時は (1,1,1) として albedo.rgb をそのまま使用 (SRGBToLinear(1)=1)。
    const float4 rawAlbedo = (textureMask & (1u << 0))
        ? texAlbedo.SampleGrad(sampDefault, baseUv, uvDx, uvDy)
        : float4(1.0f, 1.0f, 1.0f, 1.0f);
    float  alpha = rawAlbedo.a * albedo.a;
    clip(alpha - alphaCutoff);

    /// @note カットアウトのカバレッジは、変位前の UV でシャドウ・深度・速度パスと共有する。
    const ParallaxSurface parallax = ResolveParallaxSurface(FbzzPixelSlot(FBZZ_PARALLAX_HEIGHT_SLOT), sampDefault,
        baseUv, uvDx, uvDy, p.worldPos, worldPositionDx, worldPositionDy, _matPad1.z, textureMask);
    const float2 uv = parallax.uv;
    float3 baseColor = rawAlbedo.rgb;
    [branch]
    if ((textureMask & 1u) && any(uv != baseUv))
        baseColor = texAlbedo.SampleGrad(sampDefault, uv, uvDx, uvDy).rgb;
    float3 col = SRGBToLinear(baseColor) * albedo.rgb * FBZZ_ObjectTint();

    float3 N = SafeNormalize(p.normal, float3(0.0f, 1.0f, 0.0f));
    if (textureMask & (1u << 1))
    {
        float3 ns = texNormal.SampleGrad(sampDefault, uv, uvDx, uvDy).rgb;
        float3 nm = ApplyNormalMap(ns, N, SafeNormalize(p.tangent, float3(1.0f, 0.0f, 0.0f)));
        N = SafeNormalize(lerp(N, nm, saturate(normalStrength)), N);
    }
    N = ApplyParallaxSurfaceNormal(N, parallax, (textureMask & 2u) ? normalStrength : 0.0f);

    /// @note Metallic / Roughness (glTF 規約: G=roughness, B=metallic)
    float met   = metallic;
    float rough = roughness;
    if (textureMask & (1u << 2))
    {
        float2 mr = texMetallicRough.SampleGrad(sampDefault, uv, uvDx, uvDy).gb;
        rough = mr.x;
        met   = mr.y;
    }

    /// @note 濡れは素材の値なので、法線分散のフィルタより先に掛ける。
    /// @note 逆順にすると、AA で持ち上げた粗さを濡れが再び下げてちらつきが戻る。
    WetSurface wet;
    [branch]
    if (weatherWetness > 0.0f && (textureMask & (1u << 7)))
        wet = ApplyLeafWetness(col, saturate(rough), texLeafWetness.SampleGrad(sampDefault, uv, uvDx, uvDy), p.tangent, N);
    else
        wet = ApplyWetness(col, saturate(rough), N);
    col   = wet.albedo;
    rough = wet.roughness;
    N = OrientSurfaceNormal(N, frontFace, _matPad1.y, worldPositionDx, worldPositionDy);

    /// @note 1 面の法線分散は、別オブジェクトの法線が混ざる GBuffer 読み取りより前に測る。
    rough = FilterSpecularRoughness(N, rough);

    /// @note Forward PBR と同じ UV と sRGB デコードを使い、出力は線形 HDR のまま保持する。
    /// @see https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#additional-textures glTF 2.0 §3.9.3 emissive texture
    const float3 emissionTexture = (textureMask & (1u << 3))
        ? SRGBToLinear(texEmissive.SampleGrad(sampDefault, uv, uvDx, uvDy).rgb)
        : float3(1.0f, 1.0f, 1.0f);

    const float materialAO = parallax.occlusion * ((textureMask & (1u << 4))
        ? lerp(1.0f, texAO.SampleGrad(sampDefault, uv, uvDx, uvDy).r, occlusionStrength)
        : 1.0f);

    GBufferOut o;
    o.albedoRoughness = float4(col, rough);
    /// @note 法線は [-1,1] → [0,1] にエンコード (復元: n*2-1)
    o.normalMetallic  = float4(N * 0.5f + 0.5f, met);
    /// @note 正規化した描画マテリアルが、float@84 に opaque 0 / supportedGlass 1 / unsupportedTypedGlass 2 を与える。アルファは発光エネルギーではない。
    o.emission = float4(emissionTexture * emissiveColor * emissiveScale, PackGBufferSurface(_matPad1.x, materialAO));
    return o;
}
