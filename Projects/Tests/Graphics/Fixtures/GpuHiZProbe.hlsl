/// @file    GpuHiZProbe.hlsl
/// @brief   テストの深度を描き、GPU 遮蔽階層の値をカラーへ出す。
/// @author  Hasegawa Jin
/// @date    2026-11-07
#include "../../../../Assets/Shaders/Pipeline/HiZOcclusion.hlsli"

cbuffer ProbeConstants : register(b0)
{
    float g_depth;
    uint g_probeIndex;
    uint g_readPyramid;
    float g_centerY; ///< 判定する箱の中心の NDC の Y。0 ならビューポートの中央。
};

/// @brief MeshOcclusionCull.cs.hlsl が書く描画引数 1 件。20 バイトのストライドを合わせて読む。
struct ProbeIndexedArguments
{
    uint indexCount;
    uint instanceCount;
    uint startIndex;
    int baseVertex;
    uint startInstance;
};

cbuffer BindlessIndicesConstants : register(b14)
{
    uint4 g_bindlessPixel[8];
    uint4 g_bindlessVertex;
    uint4 g_bindlessUav[2];
};

struct ProbeVertex
{
    float4 position : SV_Position;
    nointerpolation float value : TEXCOORD0;
};

ProbeVertex VSMain(uint vertex : SV_VertexID)
{
    ProbeVertex output;
    output.position = float4(float2(vertex & 1u, vertex >> 1u) * 4.0f - 1.0f, g_depth, 1.0f);
    output.value = 0.0f;
    if (g_readPyramid == 6) {
        // 6: メッシュ判定の描画引数を読み、候補 g_probeIndex の instanceCount (0 なら判定で落ちた) を出す。
        StructuredBuffer<ProbeIndexedArguments> arguments = ResourceDescriptorHeap[g_bindlessVertex.y];
        output.value = (float)arguments[g_probeIndex].instanceCount;
    } else if (g_readPyramid != 0) {
        // DrawCall::vsBuffers[0] はインスタンス用スロットの次に束縛される。
        StructuredBuffer<float> pyramid = ResourceDescriptorHeap[g_bindlessVertex.y];
        if (g_readPyramid == 1) {
            output.value = pyramid[g_probeIndex];
        } else {
            const float4x4 identity = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
            // 2/3: ビューポートや遠平面と交わる候補を残す (通常 Z / Reversed-Z)。4/5: このビューに描かれる部分だけで判定する。
            const bool reversedZ = g_readPyramid == 3 || g_readPyramid == 5;
            const bool clipToView = g_readPyramid >= 4;
            output.value = OccludedByHiZRegion(float3(0, g_centerY, g_depth), float3(0.05f, 0.05f, 0.05f), identity,
                uint2(37, 9), uint4(g_probeIndex, 0, 18, 9), reversedZ, clipToView, pyramid) ? 1.0 : 0.0;
        }
    }
    return output;
}

float4 PSMain(ProbeVertex input) : SV_Target0
{
    return float4(input.value, 1.0f, 0.0f, 1.0f);
}
