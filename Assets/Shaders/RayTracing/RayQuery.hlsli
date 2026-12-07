/// @file    RayQuery.hlsli
/// @brief   プロジェクトのシェーダーにワールド空間の三角形交差と表面データを返す。
/// @author  Hasegawa Jin
/// @date    2026-12-01
#ifndef FBZZ_PROJECT_RAY_QUERY_HLSLI
#define FBZZ_PROJECT_RAY_QUERY_HLSLI
#include "Common/BindlessIndices.hlsli"
#include "RayTracing/RayMaterial.hlsli"

static const uint FBZZ_RAY_QUERY_MISS = 0u;
static const uint FBZZ_RAY_QUERY_HIT = 1u;
static const uint FBZZ_RAY_QUERY_UNAVAILABLE = 2u;
static const uint FBZZ_RAY_QUERY_NO_EXCLUSION = 0xFFFFFFFFu;
static const uint FBZZ_RAY_QUERY_INSTANCE_MASK = 0xFFu;
static const uint FBZZ_RAY_QUERY_VERTEX_STRIDE = 60u;
static const uint FBZZ_RAY_QUERY_NORMAL_OFFSET = 12u;

/// @note Graphics/Features/RayTracing/Scene/RayGeometryCache.hpp の RayHitRecord と同じ配置。
struct FbzzQueryHitRecord {
    uint vertexSrv;
    uint indexSrv;
    uint vertexStride;
    uint positionOffset;
    uint firstVertex;
    uint firstIndex;
    uint indexCount;
    uint vertexCount;
    uint objectIndex;
    uint objectGeneration;
    uint sceneGenerationLow;
    uint sceneGenerationHigh;
};

struct FbzzRayHit {
    float distance; ///< 原点から交差点までの距離 [m]。
    float3 position; ///< 交差点のワールド座標 [m]。
    float3 geometricNormal; ///< レイと対向する三角形のワールド法線。
    float3 normal; ///< 補間とノーマルマップを適用したワールド法線。
    float2 uv; ///< UV タイリングを適用する前の補間座標。
    RaySurfaceRecord material; ///< テクスチャを評価した線形色と PBR 定数。
    float ambientOcclusion; ///< マテリアルが供給する遮蔽係数。
    uint objectIndex; ///< ヒットした実体のシーン内の添字。
    uint objectGeneration; ///< 実体添字の再利用を識別する世代。
    uint instanceId; ///< TLAS とヒット表が共有する添字。
    uint primitiveId; ///< インスタンス内の三角形番号。
    bool frontFace; ///< レイが三角形の表側に当たったか。
};

bool FbzzRayTriangleIndices(FbzzQueryHitRecord record, uint primitive, out uint3 indices)
{
    indices = primitive * 3u + uint3(0, 1, 2);
    if (record.vertexSrv == 0xFFFFFFFFu || record.vertexStride != FBZZ_RAY_QUERY_VERTEX_STRIDE || record.positionOffset != 0u) {
        return false;
    }
    if (record.indexCount != 0u) {
        if (record.indexSrv == 0xFFFFFFFFu || indices.z >= record.indexCount) {
            return false;
        }
        ByteAddressBuffer indexBuffer = ResourceDescriptorHeap[NonUniformResourceIndex(record.indexSrv)];
        indices = indexBuffer.Load3((record.firstIndex + indices.x) * 4u);
    }
    return all(indices < record.vertexCount);
}

/// @param[in] ray ワールド空間の原点・方向。方向は内部で単位化し、TMin/TMax を m として使う。
/// @param[in] mask 照会に含める DXR インスタンスマスクの下位 8 ビット。
/// @param[in] instanceCount Bind と同じ Ray Scene のインスタンス件数。0 は空集合。
/// @param[in] excludedObjectIndex 照会から除外する実体の添字。除外しない場合は FBZZ_RAY_QUERY_NO_EXCLUSION。
/// @param[in] excludedObjectGeneration 除外したい実体の世代。
/// @param[out] hit HIT 時に有効なヒット情報。MISS と UNAVAILABLE ではゼロ。
/// @return MISS、HIT、または表面を検証できなかった場合の UNAVAILABLE。
/// @see https://microsoft.github.io/DirectX-Specs/d3d/Raytracing.html#rayquery DXR Inline Raytracing / RayQuery。
uint FbzzTraceRay(RayDesc ray, uint mask, uint instanceCount, uint excludedObjectIndex,
    uint excludedObjectGeneration, out FbzzRayHit hit)
{
    hit = (FbzzRayHit)0;
    const float directionLengthSquared = dot(ray.Direction, ray.Direction);
    if (!all(isfinite(ray.Origin)) || !isfinite(directionLengthSquared) || directionLengthSquared <= 0.0f
        || !isfinite(ray.TMin) || !isfinite(ray.TMax) || ray.TMin < 0.0f || ray.TMax <= ray.TMin) {
        return FBZZ_RAY_QUERY_UNAVAILABLE;
    }
    mask &= FBZZ_RAY_QUERY_INSTANCE_MASK;
    if (instanceCount == 0u || mask == 0u) {
        return FBZZ_RAY_QUERY_MISS;
    }
    ray.Direction *= rsqrt(directionLengthSquared);

    RaytracingAccelerationStructure scene = ResourceDescriptorHeap[FbzzPixelSlot(SRV_RAY_SCENE_SLOT)];
    StructuredBuffer<FbzzQueryHitRecord> records = ResourceDescriptorHeap[FbzzPixelSlot(SRV_RAY_HIT_RECORDS_SLOT)];
    StructuredBuffer<RaySurfaceRecord> materials = ResourceDescriptorHeap[FbzzPixelSlot(SRV_RAY_MATERIALS_SLOT)];
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | RAY_FLAG_CULL_BACK_FACING_TRIANGLES> query;
    const bool excludesObject = excludedObjectIndex != FBZZ_RAY_QUERY_NO_EXCLUSION;
    query.TraceRayInline(scene, excludesObject ? RAY_FLAG_FORCE_NON_OPAQUE : RAY_FLAG_NONE, mask, ray);

    // アルファカットの候補は、ラスタと同じしきい値以上の場合に限って確定する。
    while (query.Proceed()) {
        const uint instanceId = query.CandidateInstanceID();
        if (instanceId >= instanceCount) {
            return FBZZ_RAY_QUERY_UNAVAILABLE;
        }
        const FbzzQueryHitRecord record = records[instanceId];
        if (excludesObject && record.objectIndex == excludedObjectIndex && record.objectGeneration == excludedObjectGeneration) {
            continue;
        }
        const RaySurfaceRecord material = materials[instanceId];
        if (material.alphaCutoff > 0.0f) {
            uint3 indices;
            if (!FbzzRayTriangleIndices(record, query.CandidatePrimitiveIndex(), indices)) {
                return FBZZ_RAY_QUERY_UNAVAILABLE;
            }
            const float2 uv = RayLoadUv(record.vertexSrv, record.vertexStride, record.firstVertex, indices,
                query.CandidateTriangleBarycentrics());
            const float alpha = RayMaterialOpacity(material, uv);
            if (!isfinite(alpha)) {
                return FBZZ_RAY_QUERY_UNAVAILABLE;
            }
            if (alpha < material.alphaCutoff) {
                continue;
            }
        }
        query.CommitNonOpaqueTriangleHit();
    }

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT) {
        return FBZZ_RAY_QUERY_MISS;
    }
    const uint instanceId = query.CommittedInstanceID();
    if (instanceId >= instanceCount) {
        return FBZZ_RAY_QUERY_UNAVAILABLE;
    }
    const FbzzQueryHitRecord record = records[instanceId];
    const RaySurfaceRecord material = materials[instanceId];
    const uint primitive = query.CommittedPrimitiveIndex();
    uint3 indices;
    if (material.supported == 0u || !FbzzRayTriangleIndices(record, primitive, indices)) {
        return FBZZ_RAY_QUERY_UNAVAILABLE;
    }

    // 反転拡縮でも頂点の巻き順を保ち、補間法線は逆転置でワールドへ変換する。
    const float2 barycentrics = query.CommittedTriangleBarycentrics();
    const float3 weights = float3(1.0f - barycentrics.x - barycentrics.y, barycentrics);
    ByteAddressBuffer vertices = ResourceDescriptorHeap[NonUniformResourceIndex(record.vertexSrv)];
    const uint3 addresses = (record.firstVertex + indices) * record.vertexStride;
    const float3 vertex = asfloat(vertices.Load3(addresses.x));
    const float3 edge1 = asfloat(vertices.Load3(addresses.y)) - vertex;
    const float3 edge2 = asfloat(vertices.Load3(addresses.z)) - vertex;
    const float3x3 objectToWorld = (float3x3)query.CommittedObjectToWorld3x4();
    const float3x3 worldToObject = (float3x3)query.CommittedWorldToObject3x4();
    const float3 geometric = cross(mul(objectToWorld, edge1), mul(objectToWorld, edge2));
    const float3 interpolated = weights.x * asfloat(vertices.Load3(addresses.x + FBZZ_RAY_QUERY_NORMAL_OFFSET))
        + weights.y * asfloat(vertices.Load3(addresses.y + FBZZ_RAY_QUERY_NORMAL_OFFSET))
        + weights.z * asfloat(vertices.Load3(addresses.z + FBZZ_RAY_QUERY_NORMAL_OFFSET));
    const float3 worldGeometry = SafeNormalize(geometric, -ray.Direction);
    const float3 worldNormal = SafeNormalize(mul(interpolated, worldToObject), worldGeometry);
    const float3 tangent = RayLoadTangent(record.vertexSrv, record.vertexStride, record.firstVertex, indices,
        barycentrics, objectToWorld);

    FbzzRayHit result = (FbzzRayHit)0;
    result.frontFace = query.CommittedTriangleFrontFace();
    result.geometricNormal = dot(worldGeometry, ray.Direction) <= 0.0f ? worldGeometry : -worldGeometry;
    result.uv = RayLoadUv(record.vertexSrv, record.vertexStride, record.firstVertex, indices, barycentrics);
    if (!RayMaterialEvaluate(material, result.uv, worldNormal, tangent, result.material, result.normal, result.ambientOcclusion)) {
        return FBZZ_RAY_QUERY_UNAVAILABLE;
    }
    result.distance = query.CommittedRayT();
    result.position = ray.Origin + result.distance * ray.Direction;
    result.objectIndex = record.objectIndex;
    result.objectGeneration = record.objectGeneration;
    result.instanceId = instanceId;
    result.primitiveId = primitive;
    hit = result;
    return FBZZ_RAY_QUERY_HIT;
}

#endif
