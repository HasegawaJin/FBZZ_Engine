/// @file    InstanceLodCull.cs.hlsl
/// @brief   常駐インスタンスの可視判定と LOD から、読み戻し無しで ID とパーツ描画数を作る。
/// @author  Hasegawa Jin
/// @date    2026-10-10
#include "Common/Binding.hlsli"
#include "Common/BindlessIndices.hlsli"
#include "Common/VisibleInstanceId.hlsli"
#include "Pipeline/HiZOcclusion.hlsli"
struct Record { float4x4 world; float4x4 normal; float4x4 previousWorld; float4 bounds; };
struct View {
    float4 planes[6];
    float4 cameraProjection, metrics, heights;
    uint4 counts, firstParts;
    float4 forward, culling;
    float4x4 terrainViewProjection;
    uint4 terrainDepth;
    uint4 vegetation;
    uint4 shadowViewport;
    float4 transition; ///< @note x = 次の LOD を混ぜ始める画面高の倍率、yz = 描画距離の端で消え始める・消え切る距離、w = 使ってよい最も詳細な LOD。
};
struct Args { uint offset; uint indexCount; uint instanceCount; uint startIndex; int baseVertex; uint startInstance; };
FBZZ_SBUFFER_T(Record,g_records,SRV_CULL_CANDIDATES_SLOT);
FBZZ_SBUFFER_T(View,g_view,SRV_CULL_VIEW_SLOT);
FBZZ_SBUFFER_T(uint,g_partLods,SRV_INSTANCE_PART_LODS_SLOT);
static const uint VEGETATION_SLOTS = SRV_VEGETATION_SLOTS_SLOT;
FBZZ_SBUFFER_T(uint,g_vegetationSlots,VEGETATION_SLOTS);
FBZZ_RWSBUFFER_T(uint,g_ids,UAV_CULL_VISIBLE_SLOT);
FBZZ_RWSBUFFER_T(Args,g_args,UAV_CULL_ARGUMENTS_SLOT);
static const uint TERRAIN_HIZ_SLOT = SRV_TERRAIN_HIZ_SLOT;
FBZZ_SBUFFER_T(float,g_terrainHiZ,TERRAIN_HIZ_SLOT);

bool OccludedByShadowHiZ(const View light, float3 center, float radius)
{
    if (light.terrainDepth.x == 0 || light.shadowViewport.z == 0) return false;
    return OccludedByHiZRegion(center, radius.xxx, light.terrainViewProjection, light.terrainDepth.xy,
        uint4(light.shadowViewport.xy, light.shadowViewport.zz), light.shadowViewport.w != 0, false, g_terrainHiZ);
}

#if !defined(FBZZ_INSTANCE_CASCADE_CULL)
FBZZ_SBUFFER_T(float4,g_occlusion,SRV_INSTANCE_OCCLUSION_SLOT);
/// @note 現在のビューに対する保守的な CPU 深度。前フレームへの問い合わせも、CPU への可視性の読み戻しも行わない。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3d11/conservative-rasterization Fully covered cells only.
bool Occluded(float3 center, float radius)
{
    const float4 metrics = g_occlusion[8];
    if (metrics.w <= 0 || radius <= 0 || !all(isfinite(float4(center, radius)))) return false;
    const float4 samplePosition = float4(center, 1);
    const float3 viewCenter = float3(dot(g_occlusion[0], samplePosition), dot(g_occlusion[1], samplePosition), dot(g_occlusion[2], samplePosition));
    if (!all(isfinite(viewCenter)) || viewCenter.z - radius <= metrics.x) return false;
    float2 low = 1.0e30, high = -1.0e30;
    [unroll] for (uint corner = 0; corner < 8; ++corner) {
        const float4 vertex = float4(viewCenter + float3((corner & 1) ? radius : -radius,
            (corner & 2) ? radius : -radius, (corner & 4) ? radius : -radius), 1);
        const float w = dot(g_occlusion[7], vertex);
        if (!isfinite(w) || w <= 0) return false;
        const float2 ndc = float2(dot(g_occlusion[4], vertex), dot(g_occlusion[5], vertex)) / w;
        const float2 pixel = (ndc * float2(0.5, -0.5) + 0.5) * metrics.zw;
        if (!all(isfinite(pixel))) return false;
        low = min(low, pixel); high = max(high, pixel);
    }
    /// @note GPU の float の丸めに対しては、候補を広げ、深度を視点側へ寄せる。
    low -= 0.01; high += 0.01;
    if (low.x >= metrics.z || low.y >= metrics.w || high.x < 0 || high.y < 0) return false;
    const uint2 first = (uint2)floor(clamp(low, 0, metrics.zw - 1));
    const uint2 last = (uint2)floor(clamp(high, 0, metrics.zw - 1));
    const float nearest = saturate((viewCenter.z - radius - metrics.x) / (metrics.y - metrics.x)) - 1.0e-5;
    [loop] for (uint y = first.y; y <= last.y; ++y) {
        [loop] for (uint x = first.x; x <= last.x; ++x) {
            const uint pixel = y * (uint)metrics.z + x;
            if (g_occlusion[9 + pixel / 4][pixel & 3] >= nearest) return false;
        }
    }
    return true;
}
#endif

bool IntersectsFrustum(const View view, float4 sphere, float radius)
{
    if (view.counts.w!=0) {
        [unroll] for (uint plane=0;plane<6;++plane)
            if (dot(view.planes[plane].xyz,sphere.xyz)+view.planes[plane].w < -radius) return false;
    }
    return true;
}

static const uint SHADOW_CASTER_CULLED = 4u;
/// @note 常駐の球は葉の動きを含む。汎用の可視性の余白は、シャドウの足跡を変えない。
/// @see https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine#improving-non-nanite-performance Epic, projected-size culling and mesh LOD.
uint ShadowCasterMinimumLod(const View view, float4 sphere)
{
    if (!(view.forward.w > 0.0f) || !(sphere.w > 0.0f) || !all(isfinite(sphere))) return 0u;
    const float diameter = (sphere.w * view.forward.w) * 4.0f;
    if (diameter < 2.0f) return SHADOW_CASTER_CULLED;
    if (diameter <= 8.0f) return 3u;
    if (diameter <= 40.0f) return 2u;
    return diameter <= 80.0f ? 1u : 0u;
}

#if !defined(FBZZ_INSTANCE_CASCADE_CULL)
uint SmoothCoverage(float low, float high, float value)
{
    const float t = saturate((value - low) / (high - low));
    return (uint)(t * t * (3.0f - 2.0f * t) * float(FBZZ_INSTANCE_FULL_COVERAGE) + 0.5f);
}

/// @brief 境目の近くと描画距離の端で、選んだ LOD が残す画素の割合を求める。
/// @note CPU の選別 (InstanceLodRules.hpp の SelectLodTransition) と同じ規則。片方だけ変えると、経路によって絵が変わる。
/// @return x = 選んだ LOD が残す割合 [1 / 2047]、y = 残りの画素を 1 段粗い LOD が埋めるなら 1。
uint2 SelectLodTransition(const View view, uint lod, float height, float edgeDistance)
{
    if (view.transition.z > view.transition.y && edgeDistance > view.transition.y)
        return uint2(FBZZ_INSTANCE_FULL_COVERAGE - SmoothCoverage(view.transition.y, view.transition.z, edgeDistance), 0u);
    if (view.transition.x <= 1.0f || lod + 1u >= view.counts.y) return uint2(FBZZ_INSTANCE_FULL_COVERAGE, 0u);
    /// @note 混ぜる範囲がもう 1 つ手前の境目を越えると、LOD 番号が変わった直後に割合が跳ぶ。
    float start = view.heights[lod] * view.transition.x;
    if (lod > 0u) start = min(start, view.heights[lod - 1u]);
    if (start <= view.heights[lod] || height >= start) return uint2(FBZZ_INSTANCE_FULL_COVERAGE, 0u);
    const uint coverage = SmoothCoverage(view.heights[lod], start, height);
    return uint2(coverage, coverage < FBZZ_INSTANCE_FULL_COVERAGE ? 1u : 0u);
}
#endif

/// @note 各カスケードが独立した可視 ID・間接引数領域を持つ。通常ビューは常にスライス 0。
/// @see https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/interlockedadd - unique visible slots.
void AppendInstance(const View view, uint viewIndex, uint id, uint lod)
{
    const uint firstArg = viewIndex * view.counts.z;
    const uint lodArg = view.firstParts[lod];
    uint slot;
    InterlockedAdd(g_args[firstArg+lodArg].instanceCount,1,slot);
    g_ids[(viewIndex*view.counts.y+lod)*view.counts.x+slot]=id;
    [loop] for (uint part=0;part<view.counts.z;++part)
        if (part!=lodArg && g_partLods[part]==lod) InterlockedAdd(g_args[firstArg+part].instanceCount,1);
}

[numthreads(64,1,1)]
void CSMain(uint3 threadId : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const View view=g_view[0];
    uint id=threadId.x;
    uint rank=0u;
    [branch] if (view.vegetation.w!=0u) {
        const uint group=groupId.x+65535u*groupId.y;
        if (group>=view.vegetation.w) return;
        /// @note パーツ LOD の直後に、採用セルの開始位置、レーン数、セル内順位を置く。
        const uint descriptor=view.counts.z+3u*group;
        if (lane>=g_partLods[descriptor+1u]) return;
        id=g_vegetationSlots[g_partLods[descriptor]+lane];
        rank=g_partLods[descriptor+2u]+lane;
    } else if (id>=view.counts.x) return;
    const float4 sphere=g_records[id].bounds;
    if (sphere.w<0) return;
    const float radius=sphere.w+view.culling.x;
#if defined(FBZZ_INSTANCE_CASCADE_CULL)
    /// @note カスケードはカメラ距離と基準 LOD を共有する。シャドウの足跡と錐台はカスケードごとに持つ。
    uint cascadeMask = 0u;
    uint cascadeMinLods = 0u;
    const uint cascadeCount = min(view.terrainDepth.w, 4u);
    [loop] for (uint cascade=0;cascade<cascadeCount;++cascade) {
        const View light = g_view[cascade];
        const uint minimumLod = ShadowCasterMinimumLod(light, sphere);
        if (minimumLod == SHADOW_CASTER_CULLED || !IntersectsFrustum(light, sphere, radius)) continue;
        cascadeMask |= 1u << cascade;
        cascadeMinLods |= minimumLod << (2u * cascade);
    }
    if (cascadeMask == 0u) return;
#else
    const uint minimumLod = ShadowCasterMinimumLod(view, sphere);
    if (minimumLod == SHADOW_CASTER_CULLED) return;
    if (!IntersectsFrustum(view, sphere, radius)) return;
#endif
    const float3 delta=sphere.xyz-view.cameraProjection.xyz;
    const float distance=length(delta);
    const float cullDistance=view.culling.z>0.5f ? dot(delta,view.forward.xyz) : distance;
    if (view.metrics.z>0 && cullDistance-radius>view.metrics.z) return;
    const float screenHeight=2*radius*view.cameraProjection.w/view.metrics.x
        /(view.metrics.w>0.5f ? 1.0f : max(cullDistance,view.metrics.y));
    if (view.culling.y>0 && cullDistance>0 && screenHeight<view.culling.y) return;
#if !defined(FBZZ_INSTANCE_CASCADE_CULL)
    if (view.culling.w>0 && Occluded(sphere.xyz,radius)) return;
    if (OccludedByShadowHiZ(view, sphere.xyz, radius)) return;
    if (view.shadowViewport.z==0 && view.terrainDepth.x!=0 && OccludedByHiZ(sphere.xyz, radius.xxx, view.terrainViewProjection,
        view.terrainDepth.xy, g_terrainHiZ)) return;
#endif
    const float relativeHeight=2*sphere.w*view.cameraProjection.w/view.metrics.x
        /(view.metrics.w>0.5f ? 1.0f : max(distance-sphere.w,view.metrics.y));
    uint lod=view.counts.y-1;
    [loop] for (uint i=0;i<view.counts.y;++i) if (relativeHeight>=view.heights[i]) { lod=i; break; }
    const uint last=view.counts.y-1u;
    lod=max(lod,min((uint)view.transition.w,last));
#if defined(FBZZ_INSTANCE_CASCADE_CULL)
    const uint budgetedLod=view.vegetation.z!=0u && rank>=view.vegetation.z ? max(lod,min(2u,last)) : lod;
    /// @note グループ化したシャドウは、細部を保つ近いカスケードのマスクに、地形の Hi-Z スロットを再利用する。
    const uint preserveDetailMask=view.terrainDepth.z;
    [loop] while (cascadeMask != 0u) {
        const uint cascade=firstbitlow(cascadeMask);
        cascadeMask &= cascadeMask - 1u;
        if (OccludedByShadowHiZ(g_view[cascade], sphere.xyz, radius)) continue;
        const uint shadowLod=(preserveDetailMask & (1u<<cascade))!=0u ? lod : budgetedLod;
        const uint minimumLod = (cascadeMinLods >> (2u * cascade)) & 3u;
        AppendInstance(view, cascade, id, max(shadowLod, min(minimumLod, last)));
    }
#else
    /// @note シャドウキャスターで遠距離のビルボード LOD を選べるのは、投影サイズの判定だけ。
    if (view.vegetation.z!=0u && rank>=view.vegetation.z) lod=max(lod,min(2u,last));
    else if (view.vegetation.x!=0u && rank>=view.vegetation.x) lod=max(lod,min(2u,last));
    else if (view.vegetation.y!=0u && rank>=view.vegetation.y) lod=max(lod,min(1u,last));
    lod=max(lod,min(minimumLod,last));
    const uint2 transition=SelectLodTransition(view,lod,relativeHeight,cullDistance-radius);
    if (transition.x==FBZZ_INSTANCE_FULL_COVERAGE) {
        AppendInstance(view,0u,id,lod);
        return;
    }
    if (transition.x!=0u) AppendInstance(view,0u,FbzzPackVisibleInstance(id,transition.x,false),lod);
    /// @note 残りの画素を 1 段粗い LOD で埋める。詳細な側が 1 画素も残さないなら、粗い側を全画素に描く。
    if (transition.y!=0u) AppendInstance(view,0u,FbzzPackVisibleInstance(id,transition.x,transition.x!=0u),lod+1u);
#endif
}
