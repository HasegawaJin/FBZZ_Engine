/// @file    StencilVolume.hlsl
/// @brief   遮蔽物の三角形を照射球の外まで延ばし、蓋と側面を生成する。
/// @author  Hasegawa Jin
/// @date    2026-11-29
/// @see https://developer.nvidia.com/gpugems/gpugems3/part-ii-light-and-shadows/chapter-11-efficient-and-robust-shadow-volumes-using GPU Gems 3, Chapter 11
#define FBZZ_OBJECT_CONSTANTS
#include "Common/Constants.hlsli"
#include "Common/BindlessIndices.hlsli"

cbuffer VolumeConstants : register(CB_OBJECT)
{
    float4x4 casterWorld;
    float4 lightPosition;
    uint stride;
    uint positionOffset;
    uint sourceVertexCount;
    uint padding;
};

#if BINDLESS_SUPPORTED
static ByteAddressBuffer vertices = ResourceDescriptorHeap[NonUniformResourceIndex(FbzzVertexSlot(VS_SB_BUFFER0_SLOT))];
static ByteAddressBuffer indices = ResourceDescriptorHeap[NonUniformResourceIndex(FbzzVertexSlot(VS_SB_BUFFER1_SLOT))];
#else
ByteAddressBuffer vertices : register(FBZZ_REGISTER(t, SRV_MESHLET_RAW_VERTICES_SLOT));
ByteAddressBuffer indices : register(FBZZ_REGISTER(t, SRV_MESHLET_RAW_DATA_SLOT));
#endif

float4 VSMain(uint id : SV_VertexID) : SV_Position
{
    // 0..2 が手前の蓋、3..5 が照射球の外側の蓋。内部の共有辺は集計時に相殺される。
    static const uint corners[24] = {
        0,2,1, 3,4,5, 0,1,4, 0,4,3, 1,2,5, 1,5,4, 2,0,3, 2,3,5
    };
    uint3 source = indices.Load3((id / 24) * 12);
    if (any(source >= sourceVertexCount)) {
        return float4(0, 0, 0, 1);
    }
    float3 positions[3];
    [unroll] for (uint index = 0; index < 3; ++index) {
        float3 local = asfloat(vertices.Load3(source[index] * stride + positionOffset));
        positions[index] = mul(float4(local, 1), casterWorld).xyz;
    }

    // 巻き順や負のスケールにかかわらず、各体積の内外でカウンターの向きを揃える。
    float3 face = cross(positions[1] - positions[0], positions[2] - positions[0]);
    float signedVolume = dot(face, positions[0] - lightPosition.xyz);
    if (abs(signedVolume) <= 1e-7f * length(face)) {
        return float4(0, 0, 0, 1);
    }
    uint corner = corners[id % 24];
    uint vertex = corner % 3;
    if (signedVolume < 0 && vertex != 0) {
        vertex = 3 - vertex;
    }
    float3 direction = positions[vertex] - lightPosition.xyz;
    // 裏蓋の平面全体を光源の半径より遠くへ置く。平行投影でも有限の w を保つ。
    const float extend = corner >= 3 ? lightPosition.w * length(face) / abs(signedVolume) : 0.0001f;
    return mul(float4(positions[vertex] + direction * extend, 1), viewProjection);
}

float4 PSMain() : SV_Target { return 0; }
