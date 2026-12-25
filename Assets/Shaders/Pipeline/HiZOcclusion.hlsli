/// @file    HiZOcclusion.hlsli
/// @brief   Reversed-Z 階層から現在ビューの遮蔽を判定する。
/// @author  Hasegawa Jin
/// @date    2026-11-12
#ifndef FBZZ_HIZ_OCCLUSION_HLSLI
#define FBZZ_HIZ_OCCLUSION_HLSLI

/// @brief ワールド空間の軸平行な箱を深度のビューポートへ投影し、覆うすべてのセルより奥に隠れているかを返す。
/// @note 境界は、クリップ空間の演算とラスタライズの標本位置に合わせて広げる。ニアプレーンと交わる場合は候補を残す。
/// @param[in] center 箱の中心 (ワールド空間)。
/// @param[in] extent 箱の半分の大きさ [m]。0 の軸があってもよい (平らな板)。境界球しか無い候補は、各軸に半径を渡す。
/// @param[in] clipToView true なら、ビューポートの外と遠平面の先を切り捨て、このビューに描かれる部分だけで判定する。
/// @note 切り捨てた部分はこのビューに描かれないので、隠れているかを問う必要がない。false ならビューポートや遠平面と交わる候補を残す (影のタイル)。
/// @see https://developer.nvidia.com/gpugems/gpugems2/part-v-image-oriented-computing/chapter-42-conservative-rasterization Conservative Depth.
bool OccludedByHiZRegion(float3 center, float3 extent, float4x4 viewProjection, uint2 size,
    uint4 viewport, bool reversedZ, bool clipToView, StructuredBuffer<float> hierarchy)
{
    // 大きさの無い箱は境界が未確定の候補なので、判定せずに残す。
    if (any(extent < 0) || !any(extent > 0) || !all(isfinite(center)) || !all(isfinite(extent))) return false;
    const float4 position = float4(center, 1);
    const float4 clipCenter = mul(position, viewProjection);
    const float4 clipX = extent.x * viewProjection[0];
    const float4 clipY = extent.y * viewProjection[1];
    const float4 clipZ = extent.z * viewProjection[2];
    const float4 error = 2.0e-6 * (mul(abs(position), abs(viewProjection))
        + abs(clipX) + abs(clipY) + abs(clipZ)) + 1.0e-7;
    if (!all(isfinite(error))) return false;

    float2 low = 1.0, high = -1.0;
    float nearest = reversedZ ? 0.0 : 1.0;
    [unroll] for (uint corner = 0; corner < 8; ++corner) {
        const float4 clip = clipCenter + ((corner & 1) ? clipX : -clipX)
            + ((corner & 2) ? clipY : -clipY) + ((corner & 4) ? clipZ : -clipZ);
        const float minW = clip.w - error.w;
        const float maxZ = clip.z + error.z;
        // Reversed-Z では z <= 0 が遠平面の先、z >= w が近面の手前。通常の Z ではその逆になる。
        const bool crossesNear = reversedZ ? maxZ >= minW : clip.z - error.z <= 0;
        const bool crossesFar = reversedZ ? clip.z - error.z <= 0 : maxZ >= minW;
        if (!all(isfinite(clip)) || minW <= 0 || crossesNear || (crossesFar && !clipToView)) return false;
        const float2 ndc = clip.xy / clip.w;
        const float2 margin = (error.xy + abs(ndc) * error.w) / minW;
        low = min(low, ndc - margin);
        high = max(high, ndc + margin);
        nearest = reversedZ ? max(nearest, maxZ / minW)
            : min(nearest, (clip.z - error.z) / (clip.w + error.w));
    }

    const float2 dimensions = float2(viewport.zw);
    float2 firstPixel = float2(low.x * 0.5 + 0.5, 0.5 - high.y * 0.5) * dimensions - 1.0;
    float2 lastPixel = float2(high.x * 0.5 + 0.5, 0.5 - low.y * 0.5) * dimensions + 1.0;
    if (!all(isfinite(float4(firstPixel, lastPixel)))) return false;
    if (clipToView) {
        // ビューポートに 1 画素も掛からない候補は判定せずに残す (視錐台の判定に任せる)。
        if (any(lastPixel < 0) || any(firstPixel >= dimensions)) return false;
        firstPixel = max(firstPixel, 0.0);
        lastPixel = min(lastPixel, dimensions - 1.0);
    } else if (any(firstPixel < 0) || any(lastPixel >= dimensions)) {
        return false;
    }

    /// @note レベルは隙間なく詰め、ceil(viewport/4) から始めて切り上げ半減で 1×1 まで続ける。
    uint2 tiles = (size + 3u) / 4u;
    uint2 first = (uint2(floor(firstPixel)) + viewport.xy) / 4u;
    uint2 last = (uint2(floor(lastPixel)) + viewport.xy) / 4u;
    uint levelOffset = 0u;
    [loop] while (any(last - first > 1u)) {
        levelOffset += tiles.x * tiles.y;
        tiles = (tiles + 1u) / 2u;
        first /= 2u;
        last /= 2u;
    }
    /// @note 最遠深度への縮約により、遮蔽物の穴を含む空きピクセルが保たれる。
    const float guardedNearest = nearest + (reversedZ ? 1.0e-5 : -1.0e-5);
    [loop] for (uint y = first.y; y <= last.y; ++y) {
        [loop] for (uint x = first.x; x <= last.x; ++x) {
            const float depth = hierarchy[levelOffset + y * tiles.x + x];
            if (!isfinite(depth) || depth < 0.0 || depth > 1.0) return false;
            if (reversedZ ? depth <= guardedNearest : depth >= guardedNearest) return false;
        }
    }
    return true;
}

/// @brief 深度の全体をビューポートとして、このビューに描かれる部分だけで箱の遮蔽を判定する。
bool OccludedByHiZ(float3 center, float3 extent, float4x4 viewProjection, uint2 size,
    StructuredBuffer<float> hierarchy)
{
    return OccludedByHiZRegion(center, extent, viewProjection, size, uint4(0u, 0u, size), true, true, hierarchy);
}

#endif
