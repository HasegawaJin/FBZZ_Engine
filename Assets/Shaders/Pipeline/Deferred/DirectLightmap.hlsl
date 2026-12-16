/// @file    DirectLightmap.hlsl
/// @brief   受光面の Point / Spot 拡散直接光を UV2 照度へ置き換える。
/// @author  Hasegawa Jin
/// @date    2026-12-02
#define FBZZ_MATERIAL_CONSTANTS
#include "Common/Constants.hlsli"
#include "Common/Space.hlsli"
#include "Platform/Backend.hlsli"
#define FBZZ_NO_SCREEN_SHADING 1
#include "Rendering/Lighting.hlsli"
#include "Rendering/Shadow.hlsli"

FBZZ_TEX2D(texAtlas, TEX_ALBEDO_SLOT);
FBZZ_TEX2D(texGBuffer0, TEX_GBUFFER0_SLOT);
FBZZ_TEX2D(texGBuffer1, TEX_GBUFFER1_SLOT);
FBZZ_TEX2D(texDepth, TEX_DEPTH_SLOT);
FBZZ_TEX2D_T(float, texOpaqueDepth, TEX_SCENE_DEPTH_SLOT); // 先に描いた Forward の不透明物を含む深度。
FBZZ_VS_SBUFFER(float2, lightmapUvs, 1);
SamplerState lightmapSampler : register(SAMPLER_LINEAR_CLAMP);

cbuffer DirectLightmapTiles : register(CB_MATERIAL)
{
    float4 lightmapTiles[64]; // x = ライト ID、yz = タイル原点、w = 元の光量。
};

struct LightmapPixel
{
    float4 position : SV_Position;
    float2 uv2 : TEXCOORD0;
    float3 baseNormal : TEXCOORD1;
};

LightmapPixel VSMain(float3 position : POSITION, float3 normal : NORMAL, uint vertexId : SV_VertexID)
{
    LightmapPixel output;
    output.position = mul(mul(float4(position, 1.0f), world), viewProjection);
    output.uv2 = lightmapUvs[vertexId];
    output.baseNormal = SafeNormalize(mul(normal, (float3x3)worldInvTranspose), float3(0, 1, 0));
    return output;
}

float4 PSMain(LightmapPixel pixel, bool frontFace : SV_IsFrontFace) : SV_Target0
{
    // 深度を照合し、受光メッシュより手前の車両や他の形状への書き込みを防ぐ。
    const int3 pixelCoord = int3(int2(pixel.position.xy), 0);
    const float depth = texDepth.Load(pixelCoord).r;
    const float depthTolerance = max(abs(depth) * 4.0e-7f, 1.0e-10f);
    if (!frontFace || abs(depth - pixel.position.z) > depthTolerance || IsFarDepth(depth) || clusterDebugMode != 0)
        discard;
    // GBuffer に入らない不透明物が手前にある画素へも足さない。
    if (IsBindlessValid(FbzzPixelSlot(TEX_SCENE_DEPTH_SLOT)) && texOpaqueDepth.Load(pixelCoord) > depth)
        discard;

    uint width, height;
    texDepth.GetDimensions(width, height);
    const float2 screenUv = pixel.position.xy / float2(width, height);
    const float3 worldPos = ReconstructWorldPos(screenUv, depth, invViewProjection);
    const float4 gb0 = texGBuffer0.Load(pixelCoord);
    const float4 gb1 = texGBuffer1.Load(pixelCoord);
    const float3 N = SafeNormalize(gb1.rgb * 2.0f - 1.0f, float3(0, 1, 0));
    const float3 baseNormal = SafeNormalize(pixel.baseNormal, N);
    const float3 V = SafeNormalize(cameraPos - worldPos, N);
    const float metal = saturate(gb1.a);
    const float materialRoughness = clamp(gb0.a, 0.045f, 1.0f);

    // UV2 の勾配をアトラス内のタイルへ変換し、光源ごとに別の入射照度を読む。
    const float2 atlasGrid = objectParams.xy;
    const float inset = 0.5f / objectParams.z;
    const float2 localUv = clamp(pixel.uv2, inset, 1.0f - inset);
    const float2 uvDx = ddx(pixel.uv2) / atlasGrid;
    const float2 uvDy = ddy(pixel.uv2) / atlasGrid;
    const uint tileCount = min((uint)objectParams.w, 64u);
    FBZZWaterMediumSample receiverMedium = (FBZZWaterMediumSample)0;
    FBZZWaterMediumQueryContext receiverContext;
    const bool receiverInWater = FBZZ_WaterMediumHeader(receiverContext)
        && FBZZ_QueryWaterReceiverMediumWithContext(worldPos, receiverContext, receiverMedium);

    float3 correction = 0.0f;
    FBZZ_PUNCTUAL_BEGIN_PBR(worldPos, pixel.position.xy, N, V, gb0.rgb, metal, materialRoughness)
        if (_fbzzLight.type != FBZZ_LIGHT_TYPE_POINT && _fbzzLight.type != FBZZ_LIGHT_TYPE_SPOT)
            continue;
        [loop]
        for (uint tileIndex = 0; tileIndex < tileCount; ++tileIndex)
        {
            const float4 tile = lightmapTiles[tileIndex];
            if (tile.x != _fbzzLight.halfHeight)
                continue;

            const float distance = length(_fbzzLight.position - worldPos);
            float unshadowed = _fbzzLight.intensity * LightAttenuation(distance, _fbzzLight.range);
            if (_fbzzLight.type == FBZZ_LIGHT_TYPE_SPOT)
                unshadowed *= SpotConeWeight(ps.L, _fbzzLight.direction, _fbzzLight.innerCos, _fbzzLight.outerCos);
            if (unshadowed <= 0.0f)
                break;

            const float4 baked = texAtlas.SampleGrad(lightmapSampler, (tile.yz + localUv) / atlasGrid, uvDx, uvDy);
            const float combinedVisibility = saturate(ps.intensity / unshadowed);
            // Atlas の深度は静的・動的キャスターを含む。低い方の透過率を採用し静的影を二度掛けしない。
            const float additionalVisibility = saturate(combinedVisibility / max(baked.a, 1.0e-5f));
            const float sampleWeight = _fbzzLight.intensity / tile.w;
            const BRDFResult material = EvaluateBRDF(N, V, ps.L, gb0.rgb, metal,
                saturate(materialRoughness + ps.roughnessBias));
            const float bakedCosine = saturate(dot(baseNormal, ps.L));
            // ベース法線に焼いた入射角を、濡れや法線マップを含む材質法線に合わせる。
            if (bakedCosine <= 1.0e-4f || material.NdotL > bakedCosine * 4.0f)
                break;
            const float cosineRatio = material.NdotL / bakedCosine;
            const float3 realtime = ps.color * (ps.intensity * LIGHT_UNIT_SCALE * material.NdotL);
            const float3 transmitted = Lighting_WaterPunctualTransmittance(
                worldPos, _fbzzLight, ps, receiverInWater, receiverMedium, receiverContext);
            correction += material.diffuse * transmitted
                * (baked.rgb * (additionalVisibility * sampleWeight * cosineRatio) - realtime);
            break;
        }
    FBZZ_PUNCTUAL_END
    return float4(correction * ShadowCascadeDebugTint(worldPos), 1.0f);
}
