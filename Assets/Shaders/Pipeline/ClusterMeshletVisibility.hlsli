/// @file    ClusterMeshletVisibility.hlsli
/// @brief   直接のメッシュ描画と GPU 候補詰めが共有する可視判定。
/// @author  Hasegawa Jin
/// @date    2026-11-13
#include "Common/Binding.hlsli"
#ifndef FBZZ_CLUSTER_MESHLET_VISIBILITY_HLSLI
#define FBZZ_CLUSTER_MESHLET_VISIBILITY_HLSLI
#include "Common/VisibleInstanceId.hlsli"
#include "Pipeline/MeshletGeometry.hlsli"
#include "Pipeline/HiZOcclusion.hlsli"

/// @note インスタンス可視性が使う、208 バイトの常駐配置レコードと一致する。
struct ClusterInstanceRow { float4x4 world, normal, previousWorld; float4 bounds; };
static const uint CLUSTER_INSTANCE_DISPATCH_WIDTH = 256u;

#ifdef FBZZ_CLUSTER_COMPUTE
FBZZ_SBUFFER_T(float, g_clusterHiZ, SRV_MESHLET_HIZ_SLOT);
FBZZ_SBUFFER_T(ClusterInstanceRow, g_clusterInstances, SRV_MESHLET_INSTANCE_ROWS_SLOT);
FBZZ_SBUFFER_T(uint, g_clusterInstanceIds, SRV_MESHLET_INSTANCE_IDS_SLOT);
/// @note 先頭に ID のオフセットを持つ、24 バイトのインデックス付きインスタンスコマンドと一致する。
struct ClusterIndexedArguments { uint idOffset, indexCount, instanceCount, startIndex; int baseVertex; uint startInstance; };
FBZZ_SBUFFER_T(ClusterIndexedArguments, g_clusterIndexedArguments, SRV_MESHLET_INDEXED_ARGUMENTS_SLOT);
#else
FBZZ_SBUFFER_T(float, g_clusterHiZ, SRV_MESHLET_HIZ_DRAW_SLOT);
FBZZ_VS_SBUFFER(ClusterInstanceRow, g_clusterInstances, VS_SB_INSTANCE_SLOT);

/// @return x = メッシュレットの番号、y = 配置物の可視 ID (VisibleInstanceId.hlsli)。配置物でなければ y は 0xffffffff。
uint2 ReadClusterMeshGroup(uint3 groupId)
{
    if (g_clusterInstanceMode != 0u) {
        const uint index = groupId.y * CLUSTER_INSTANCE_DISPATCH_WIDTH + groupId.x;
        if (index >= g_clusterSelection[0]) return uint2(0xffffffffu, 0xffffffffu);
        return uint2(g_clusterSelection[index * 2u + 1u], g_clusterSelection[index * 2u + 2u]);
    }
    [branch] if (FbzzVertexSlot(VS_SB_MESHLET_SELECTION_SLOT) != 0xffffffffu)
        return uint2(g_clusterSelection[groupId.x], 0xffffffffu);
    return uint2(groupId.x, 0xffffffffu);
}
#endif

FbzzMeshletDescriptor ReadClusterMeshlet(uint index)
{
    const uint offset = index * 48u;
    const uint4 range = g_meshletRawData.Load4(offset + 32u);
    FbzzMeshletDescriptor descriptor;
    descriptor.boundsMin = asfloat(g_meshletRawData.Load4(offset));
    descriptor.boundsMax = asfloat(g_meshletRawData.Load4(offset + 16u));
    descriptor.vertexOffsetBytes = range.x;
    descriptor.primitiveOffsetBytes = range.y;
    descriptor.vertexCount = range.z;
    descriptor.primitiveCount = range.w;
    return descriptor;
}

bool IsClusterMeshletVisible(FbzzMeshletDescriptor descriptor, float4x4 objectWorld)
{
    if (descriptor.vertexCount == 0u || descriptor.vertexCount > kFbzzMeshletMaximumVertices
        || descriptor.primitiveCount == 0u || descriptor.primitiveCount > kFbzzMeshletMaximumPrimitives) return false;
    if (g_clusterNodeCount != 0u) {
        const uint row = g_clusterNodeCount + asuint(descriptor.boundsMax.w) * 3u;
        if (g_clusterPageTable[row] == 0xffffffffu) return false;
    }
    if (!IsFbzzClusterSelected(asuint(descriptor.boundsMin.w), objectWorld) || !IsFbzzMeshletVisible(descriptor, objectWorld))
        return false;
    if (any(g_clusterHiZSize == 0u)) return true;
    const float3 center = (descriptor.boundsMin.xyz + descriptor.boundsMax.xyz) * 0.5f;
    const float3 extent = (descriptor.boundsMax.xyz - descriptor.boundsMin.xyz) * 0.5f + g_clusterWindPadding;
    const float3 worldCenter = mul(float4(center, 1.0f), objectWorld).xyz;
    const float3 worldExtent = extent.x * abs(objectWorld[0].xyz)
        + extent.y * abs(objectWorld[1].xyz) + extent.z * abs(objectWorld[2].xyz);
    const float guard = max(1.0e-5f, length(abs(worldCenter) + worldExtent) * 1.0e-6f);
    // Hi-Z を作った判定の行列で投影する。描画の b0 (描くカメラ) の行列で読むと、別カメラで作った Hi-Z と画素が合わない。
    return !OccludedByHiZ(worldCenter, worldExtent + guard, g_clusterCullViewProjection, g_clusterHiZSize, g_clusterHiZ);
}

#endif /// @note FBZZ_CLUSTER_MESHLET_VISIBILITY_HLSLI
