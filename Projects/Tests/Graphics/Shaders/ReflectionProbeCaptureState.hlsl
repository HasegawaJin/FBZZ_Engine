/// @file    ReflectionProbeCaptureState.hlsl
/// @brief   Reflection capture bindings and unchanged constant-buffer bytes readback.
/// @author  Hasegawa Jin
/// @date    2026-10-02
/// @note Test shader roots do not resolve nested Common includes; b14 matches Common/BindlessIndices.hlsli.
cbuffer BindlessIndicesConstants : register(b14)
{
    uint4 gBindlessPixel[8];
    uint4 gBindlessVertex[1];
    uint4 gBindlessUav[2];
};
uint FbzzPixelSlot(uint slot) { return gBindlessPixel[slot >> 2][slot & 3]; }

cbuffer CaptureReadConstants : register(b2)
{
    uint mode;
    uint3 reserved; /// @note mode 7 では、x に調べる視点からの深さ [m] を float のビット列で入れる。
};
/// @note Exact 512B / 2800B storage views avoid interpreting integer CB members as floating-point arithmetic.
cbuffer CaptureShadowWords : register(b4) { uint4 shadowWords[32]; };
cbuffer CapturePunctualWords : register(b12) { uint4 punctualWords[175]; };
/// @note b8 (AdvancedGraphicsConstants) の先頭から screenAoStrength (336 bytes) を含む行まで。並びは Common/AdvancedGraphicsConstants.hlsli と一致させる。
cbuffer CaptureAdvancedWords : register(b8) { float4 advancedWords[22]; };
/// @note b9 (ClusterConstants)。並びは Common/ClusterConstants.hlsli と一致させる。
cbuffer CaptureClusterWords : register(b9)
{
    float2 clusterTilePx;
    float clusterSliceScale;
    float clusterSliceBias;
    uint clusterLightMode;
    uint punctualLightCount;
    uint clusterDebugMode;
    uint manyLightControl;
};

float4 VSMain(uint vertex : SV_VertexID) : SV_Position
{
    return float4(vertex == 2u ? 3.0f : -1.0f, vertex == 1u ? 3.0f : -1.0f, 0.25f, 1);
}

float4 PSMain(float4 position : SV_Position) : SV_Target
{
    if (mode == 1u) {
        const uint index = uint(position.x);
        const uint bits = index < 128u ? shadowWords[index >> 2][index & 3u]
            : punctualWords[(index - 128u) >> 2][(index - 128u) & 3u];
        return float4(bits & 255u, (bits >> 8) & 255u, (bits >> 16) & 255u, bits >> 24) / 255.0f;
    }
    if (mode == 2u) {
        const bool noAtlas = FbzzPixelSlot(8) == 0xFFFFFFFFu
            && FbzzPixelSlot(28) == 0xFFFFFFFFu && FbzzPixelSlot(31) == 0xFFFFFFFFu;
        const bool noScreen = FbzzPixelSlot(23) == 0xFFFFFFFFu && FbzzPixelSlot(24) == 0xFFFFFFFFu;
        return float4(noAtlas ? 1 : 0, noScreen ? 1 : 0, FbzzPixelSlot(29) != 0xFFFFFFFFu ? 1 : 0, 1);
    }
    if (mode == 4u) {
        return 1.0f;
    }
    if (mode == 5u) {
        // 面撮影の材質が受けた IBL (t16-18) と b8 の iblIntensity、screenAoStrength、weatherWetness。
        const bool ibl = FbzzPixelSlot(16) != 0xFFFFFFFFu && FbzzPixelSlot(17) != 0xFFFFFFFFu
            && FbzzPixelSlot(18) != 0xFFFFFFFFu;
        return float4(ibl ? 1 : 0, advancedWords[0].x, advancedWords[21].x, advancedWords[9].y);
    }
    if (mode == 6u) {
        // b8 を読まずに、IBL のどれかが束縛されたかだけを返す (キューブ撮影は b8 を束縛しない)。
        const bool ibl = FbzzPixelSlot(16) != 0xFFFFFFFFu || FbzzPixelSlot(17) != 0xFFFFFFFFu
            || FbzzPixelSlot(18) != 0xFFFFFFFFu;
        return float4(ibl ? 1 : 0, 0, 0, 1);
    }
    if (mode == 7u) {
        // ライトの供給方式と、この画素が調べるライトの本数。区切りの引き方は Rendering/ClusteredLights.hlsli の FBZZ_PunctualRange と同じ。
        uint evaluated = punctualLightCount;
        if (clusterLightMode == 2u) {
            const uint3 grid = uint3(32, 18, 24);
            const uint2 tile = min(uint2(position.xy / clusterTilePx), grid.xy - 1);
            const int slice = clamp((int)floor(log(asfloat(reserved.x)) * clusterSliceScale + clusterSliceBias), 0, (int)grid.z - 1);
            StructuredBuffer<uint> indices = ResourceDescriptorHeap[FbzzPixelSlot(30)];
            evaluated = indices[(tile.x + tile.y * grid.x + (uint)slice * grid.x * grid.y) * 65u];
        }
        return float4(clusterLightMode, evaluated, 0, 1);
    }
    return float4(0, 0, 0, 1);
}
