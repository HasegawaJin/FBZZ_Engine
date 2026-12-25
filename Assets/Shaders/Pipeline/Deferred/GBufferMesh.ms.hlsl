/// @file    GBufferMesh.ms.hlsl
/// @brief   標準 GBuffer の頂点評価とピクセルシェーダーを使い回す、静的メッシュレット経路。
/// @author  Hasegawa Jin
/// @date    2026-10-10
/// @see https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html - mesh output limits and SetMeshOutputCounts.

#define FBZZ_INSTANCE_LOD_FADE 1
#include "Common/Binding.hlsli"
#include "Pipeline/Deferred/GBuffer.hlsl"
#define FBZZ_STATIC_CLUSTER_LOD
#include "Pipeline/ClusterMeshletVisibility.hlsli"
#include "Pipeline/ClusterMeshletSkinning.hlsli"

groupshared uint g_meshletId;
groupshared uint g_instanceId;
groupshared bool g_meshletVisible;

/// @brief Emits at most 64 shared source vertices and 126 original-order local triangles for one meshlet.
/// @note 全レーンが一様な 1 回の SetMeshOutputCounts 呼び出しに到達する。出力数 0 で、無効またはカリング済みのメッシュレットを頂点読み込みの前に棄却する。
[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void MSMain(uint3 groupThreadId : SV_GroupThreadID, uint3 groupId : SV_GroupID,
    out vertices PSInput vertices[kFbzzMeshletMaximumVertices],
    out indices uint3 primitives[kFbzzMeshletMaximumPrimitives])
{
    if (groupThreadId.x == 0u) {
        const uint2 pair = ReadClusterMeshGroup(groupId);
        g_meshletId = pair.x;
        g_instanceId = pair.y;
        g_meshletVisible = pair.x < g_meshletCount && groupId.z == 0u
            && (FbzzVertexSlot(VS_SB_MESHLET_SELECTION_SLOT) != 0xffffffffu
                || (groupId.y == 0u && IsClusterMeshletVisible(ReadClusterMeshlet(pair.x), world)));
    }
    GroupMemoryBarrierWithGroupSync();

    FbzzMeshletDescriptor descriptor = (FbzzMeshletDescriptor)0;
    if (g_meshletVisible) descriptor = ReadClusterMeshlet(g_meshletId);
    const bool visible = g_meshletVisible && descriptor.vertexCount <= kFbzzMeshletMaximumVertices
        && descriptor.primitiveCount <= kFbzzMeshletMaximumPrimitives;
    const uint outputVertexCount = visible ? descriptor.vertexCount : 0u;
    const uint outputPrimitiveCount = visible ? descriptor.primitiveCount : 0u;
    SetMeshOutputCounts(outputVertexCount, outputPrimitiveCount);

    if (!visible)
        return;

    const uint laneIndex = groupThreadId.x;
    if (laneIndex < descriptor.vertexCount)
    {
        const uint sourceVertexIndex = LoadFbzzMeshletGlobalVertex(descriptor, laneIndex);
        const uint byteOffset = sourceVertexIndex * g_meshletVertexStride + g_meshletPositionOffset;
        VSInput input;
        input.position = LoadFbzzMeshletPosition(sourceVertexIndex);
        input.normal = asfloat(g_meshletRawVertices.Load3(byteOffset + 12u));
        input.tangent = asfloat(g_meshletRawVertices.Load3(byteOffset + 24u));
        input.uv = asfloat(g_meshletRawVertices.Load2(byteOffset + 36u));
        ApplyClusterSkinning(input, byteOffset);
        float4x4 objectWorld = world;
        float4x4 objectNormal = worldInvTranspose;
        if (g_clusterInstanceMode != 0u) {
            const ClusterInstanceRow instance = g_clusterInstances[FbzzVisibleInstanceSlot(g_instanceId)];
            objectWorld = instance.world;
            objectNormal = instance.normal;
        }
        PSInput vertex = GBufferVS(input, objectWorld, objectNormal);
        if (g_clusterInstanceMode != 0u) vertex.lodFade = FbzzVisibleInstanceFade(g_instanceId);
        vertices[laneIndex] = vertex;
    }

    for (uint primitiveIndex = laneIndex;
         primitiveIndex < descriptor.primitiveCount;
         primitiveIndex += 64u)
    {
        primitives[primitiveIndex] = LoadFbzzMeshletLocalTriangle(descriptor, primitiveIndex);
    }
}
