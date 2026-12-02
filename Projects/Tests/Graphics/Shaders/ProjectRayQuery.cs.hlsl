/// @file    ProjectRayQuery.cs.hlsl
/// @brief   プロジェクト向け RayQuery から HDR 読み戻し用の交差結果を出力する。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#include "../../../../Assets/Shaders/RayTracing/RayQuery.hlsli"

[numthreads(4, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    StructuredBuffer<FbzzQueryHitRecord> records = ResourceDescriptorHeap[FbzzPixelSlot(SRV_RAY_HIT_RECORDS_SLOT)];
    uint instanceCount, stride;
    records.GetDimensions(instanceCount, stride);
    RayDesc ray = {float3(0.0f, 0.0f, 0.0f), 0.0f, float3(0.0f, 0.0f, 2.0f), thread.x == 3u ? 3.0f : 10.0f};
    const uint mask = thread.x == 2u ? 0x80u : 1u;
    const uint excludedObject = thread.x == 1u ? 22u : FBZZ_RAY_QUERY_NO_EXCLUSION;
    FbzzRayHit hit;
    const uint status = FbzzTraceRay(ray, mask, instanceCount, excludedObject, 1u, hit);
    RWTexture2D<float4> output = ResourceDescriptorHeap[FbzzUavSlot(UAV_RAY_RESULT_SLOT)];
    output[thread.xy] = float4(hit.distance, hit.position.z, hit.material.baseColor.x, status);
}
