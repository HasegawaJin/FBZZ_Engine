/// @file    MotionBlur.cs.hlsl
/// @brief   ジッターを除いた物体・カメラ速度によるモーションブラー。McGuire らの再構成フィルターで合成する。
/// @author  Hasegawa Jin
/// @date    2026-06-23
/// @note b5 は Composite 前には未更新なので、画面寸法は b8 を使う。
/// @note 1 グループ = 画面の 16×16 画素のタイル。グループ内でタイルの周りの速度を見回して支配的な速度
///       (タイル最大速度の近傍最大) を求め、各画素はその方向へ標本を並べて手前と奥を比べながら混ぜる。
///       タイル最大速度と近傍最大を別パスの縮小テクスチャに置く代わりに、グループ共有メモリで1パスに収める。
/// @see https://casual-effects.com/research/McGuire2012Blur/index.html
///      McGuire, Hennessy, Bukowski, Osman, "A Reconstruction Filter for Plausible Motion Blur", I3D 2012
#include "Common/Constants.hlsli"
#include "Common/Space.hlsli"
#include "Platform/Backend.hlsli"
#include "Common/BindlessIndices.hlsli"

FBZZ_TEX2D(texColor, SRV_POST_COLOR_SLOT);
FBZZ_TEX2D_T(float, texDepth, TEX_DEPTH_SLOT);
FBZZ_TEX2D(texVelocity, TEX_VELOCITY_SLOT);

FBZZ_RWTEX2D_T(float4, OutputBlur, UAV_MOTION_BLUR_SLOT);

/// @note 1 グループが受け持つタイルの一辺 [px]。numthreads と一致させる。
static const uint TILE_SIZE = 16u;
/// @note タイルの周りの速度を見回す標本の格子の一辺。1 スレッドが 1 点を受け持つ (16×16 = 256)。
static const uint PROBE_GRID = 16u;
/// @note ぶれの全長の上限 (UV)。カメラのワープやテレポートの 1 フレームで画面全体が流れるのを防ぐ。
static const float MAX_MOTION_UV = 0.05f;
/// @note これより短いぶれ (半分の長さ、画素) は止まっているとみなす。
static const float MIN_BLUR_PIXELS = 0.5f;
/// @note 手前・奥の判定をなだらかにする深度の幅。距離に比例させ、近距離の下限を設ける [m]。
static const float SOFT_DEPTH_FRACTION = 0.02f;
static const float SOFT_DEPTH_MIN = 0.05f;

/// @note xy = 半分の長さのぶれ [px]、z = その長さの二乗。最大の z を持つ要素を残して畳み込む。
groupshared float3 gsDominant[PROBE_GRID * PROBE_GRID];

float2 ScreenSize()
{
    return float2(screenWidth, screenHeight);
}

/// @brief 画素の 1 フレームの移動量 (現 UV - 前フレーム UV)。
/// @note VelocityPass が書いた画素 (B = 1) は物体の動きを含む値を使い、それ以外は深度から再投影する (カメラの動きだけ)。
float2 FrameMotionUv(int2 pixel)
{
    /// @note 速度は VelocityPass が走ったフレームだけ束縛される。無効な添字のまま読むと未定義。
    if (IsBindlessValid(FbzzPixelSlot(TEX_VELOCITY_SLOT)))
    {
        const float3 velocity = texVelocity.Load(int3(pixel, 0)).rgb;
        if (velocity.z > 0.5f)
        {
            return velocity.xy;
        }
    }

    const float2 uv = (float2(pixel) + 0.5f) / ScreenSize();
    const float ndcZ = texDepth.Load(int3(pixel, 0)).r;
    const float3 worldPos = ReconstructWorldPos(uv, ndcZ, invViewProjection);
    float4 prevClip = mul(float4(worldPos, 1.0f), prevViewProjection);
    /// @note 前フレームのカメラの後ろにあった点は再投影できない。w で割ると向きが反転するか NaN になる。
    if (prevClip.w <= 1.0e-5f)
    {
        return float2(0.0f, 0.0f);
    }
    prevClip.xy /= prevClip.w;
    /// @note 深度の標本位置から現在ジッターを除き、VelocityVS と同じ非ジッター UV 差分に揃える。
    /// @see Docs/design/graphics-quality.md TAA の履歴: 被覆と速度の座標契約。
    const float2 jitterUv = float2(taaJitterX * 0.5f, -taaJitterY * 0.5f);
    return (uv - jitterUv) - NdcToUv(prevClip.xy);
}

/// @brief 1 フレームの移動量から、ぶれの半分の長さのベクトル [px] を求める。全長は MAX_MOTION_UV で切る。
/// @note motionBlurStrength はシャッターの開く割合 (0.5 = 180°) に、60 Hz 基準のフレーム時間の補正を掛けた値。
float2 HalfBlurPixels(float2 motionUv)
{
    float2 blurUv = motionUv * motionBlurStrength;
    const float blurLength = length(blurUv);
    if (blurLength > MAX_MOTION_UV)
    {
        blurUv *= MAX_MOTION_UV / blurLength;
    }
    return blurUv * ScreenSize() * 0.5f;
}

float ViewDepth(int2 pixel)
{
    return LinearizeDepth(texDepth.Load(int3(pixel, 0)).r, nearZ, farZ, isOrthographic);
}

/// @brief 距離 distance の点が、半分の長さ blurLength のぶれに覆われる度合い (中心ほど濃い)。
float Cone(float distance, float blurLength)
{
    return saturate(1.0f - distance / blurLength);
}

/// @brief 距離 distance の点が、半分の長さ blurLength のぶれの範囲に入っているか (縁だけなだらか)。
float Cylinder(float distance, float blurLength)
{
    return 1.0f - smoothstep(0.95f * blurLength, 1.05f * blurLength, distance);
}

/// @brief 画素ごとに散らす 0～1 の値。標本の並びを画素ごとにずらし、少ない標本数の縞を TAA で消せるノイズに変える。
/// @see https://www.iryoku.com/next-generation-post-processing-in-call-of-duty-advanced-warfare/
///      Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014 (Interleaved Gradient Noise)
float InterleavedGradientNoise(float2 pixel)
{
    return frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))));
}

[numthreads(16, 16, 1)]
void CSMain(uint3 id : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 localId : SV_GroupThreadID,
            uint groupIndex : SV_GroupIndex)
{
    const int2 screenSize = int2(screenWidth, screenHeight);
    const bool enabled = motionBlurStrength > 0.0f && motionBlurSamples > 1;

    // 1. タイルの周り (ぶれの最大の半分の長さだけ広げた範囲) を格子状に見回し、このタイルまで届くぶれだけを候補にする。
    //    全スレッドが同期に参加するので、画面外のスレッドもここでは return しない。
    const float2 reach = MAX_MOTION_UV * 0.5f * ScreenSize();
    const float2 tileMin = float2(groupId.xy * TILE_SIZE);
    const float2 tileCenter = tileMin + TILE_SIZE * 0.5f;
    const float2 regionMin = tileMin - reach;
    const float2 regionSize = float2(TILE_SIZE, TILE_SIZE) + 2.0f * reach;
    const int2 probe = clamp(int2(regionMin + (float2(localId.xy) + 0.5f) * regionSize / PROBE_GRID),
                             int2(0, 0), screenSize - 1);
    float2 probeBlur = float2(0.0f, 0.0f);
    if (enabled)
    {
        probeBlur = HalfBlurPixels(FrameMotionUv(probe));
        const float2 outside = max(abs(float2(probe) + 0.5f - tileCenter) - TILE_SIZE * 0.5f, 0.0f);
        if (length(probeBlur) < length(outside))
        {
            probeBlur = float2(0.0f, 0.0f);
        }
    }
    gsDominant[groupIndex] = float3(probeBlur, dot(probeBlur, probeBlur));
    GroupMemoryBarrierWithGroupSync();

    // 2. 最も長いぶれを畳み込みで残す。これがタイルの支配的な速度 (論文の NeighborMax) になる。
    [unroll]
    for (uint stride = (PROBE_GRID * PROBE_GRID) / 2u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride && gsDominant[groupIndex + stride].z > gsDominant[groupIndex].z)
        {
            gsDominant[groupIndex] = gsDominant[groupIndex + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    const float2 dominant = gsDominant[0].xy;

    if (id.x >= (uint)screenSize.x || id.y >= (uint)screenSize.y)
    {
        return;
    }
    const int2 pixel = int2(id.xy);
    const float4 center = texColor.Load(int3(pixel, 0));
    if (!enabled || length(dominant) < MIN_BLUR_PIXELS)
    {
        OutputBlur[pixel] = center;
        return;
    }

    // 3. 支配的な速度の向きに、中心を挟んで標本を並べる。並びは画素ごとのノイズでずらす。
    //    標本 Y が手前なら Y 自身のぶれが中心に届くか、奥なら中心のぶれが Y を覆うか、で重みを決める (論文の Algorithm 1)。
    const float centerBlur = max(length(HalfBlurPixels(FrameMotionUv(pixel))), MIN_BLUR_PIXELS);
    const float centerDepth = ViewDepth(pixel);
    const float softDepth = max(SOFT_DEPTH_MIN, centerDepth * SOFT_DEPTH_FRACTION);
    const float jitter = InterleavedGradientNoise(float2(pixel)) - 0.5f;
    const int sampleCount = min(motionBlurSamples, 32);

    float weightSum = 1.0f / centerBlur;
    float3 colorSum = center.rgb * weightSum;
    for (int i = 0; i < sampleCount; ++i)
    {
        const float t = lerp(-1.0f, 1.0f, (float(i) + jitter + 1.0f) / float(sampleCount + 1));
        const int2 samplePixel = clamp(int2(round(float2(pixel) + dominant * t)), int2(0, 0), screenSize - 1);
        const float distance = length(float2(samplePixel - pixel));
        const float sampleDepth = ViewDepth(samplePixel);
        const float sampleBlur = max(length(HalfBlurPixels(FrameMotionUv(samplePixel))), MIN_BLUR_PIXELS);

        // 標本が中心より手前か (front)、奥か (back)。同じ深さなら両方 1 で、一緒に動く面としてぶれを重ねる。
        const float front = saturate(1.0f - (sampleDepth - centerDepth) / softDepth);
        const float back = saturate(1.0f - (centerDepth - sampleDepth) / softDepth);
        const float weight = front * Cone(distance, sampleBlur)
            + back * Cone(distance, centerBlur)
            + Cylinder(distance, sampleBlur) * Cylinder(distance, centerBlur) * 2.0f;

        weightSum += weight;
        colorSum += texColor.Load(int3(samplePixel, 0)).rgb * weight;
    }

    OutputBlur[pixel] = float4(colorSum / weightSum, center.a);
}
