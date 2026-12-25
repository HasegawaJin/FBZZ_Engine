/// @file    MeshOcclusionCull.cs.hlsl
/// @brief   通常メッシュの視錐台と遮蔽を検査し、描画引数を生成する。
/// @author  Hasegawa Jin
/// @date    2026-11-12
#include "Common/Binding.hlsli"
#include "Common/BindlessIndices.hlsli"
#include "Pipeline/HiZOcclusion.hlsli"

/// @note C++ 側の MeshOcclusionCandidate (GpuHiZ.hpp) と同じ並び。
struct Candidate
{
    float4 bounds; ///< 視錐台の判定に使うワールド境界球 (xyz=中心、w=半径)。
    uint indexCount; ///< メッシュのインデックス数。
    float3 extents; ///< 遮蔽の判定に使うワールド AABB の半分の大きさ。中心は bounds.xyz と共通。
};

/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ns-d3d12-d3d12_draw_indexed_arguments
struct IndexedArguments
{
    uint indexCount;
    uint instanceCount;
    uint startIndex;
    int baseVertex;
    uint startInstance;
};

/// @note flags のビット。C++ 側の MESH_CULL_FRUSTUM / MESH_CULL_OCCLUSION (GpuHiZ.hpp) と同じ値。
static const uint MESH_CULL_FRUSTUM = 1u;
static const uint MESH_CULL_OCCLUSION = 2u;

cbuffer OcclusionView : register(FBZZ_REGISTER(b, CB_MESH_OCCLUSION_VIEW_SLOT))
{
    float4x4 viewProjection;
    float4 planes[6]; ///< 視錐台の 6 平面。xyz = 内向きの単位法線、w = 距離。CPU の Frustum::GetPlane と同じ並び。
    uint2 size;
    uint candidateCount;
    uint flags; ///< MESH_CULL_FRUSTUM / MESH_CULL_OCCLUSION の組み合わせ。
};

FBZZ_SBUFFER_T(Candidate, g_candidates, SRV_CULL_CANDIDATES_SLOT);
FBZZ_SBUFFER_T(float, g_hierarchy, SRV_TERRAIN_HIZ_SLOT);
FBZZ_RWSBUFFER_T(IndexedArguments, g_arguments, UAV_MESH_OCCLUSION_ARGUMENTS_SLOT);

/// @brief 球が視錐台の完全に外か。どれか 1 枚の平面の外側へ半径より離れていれば外とする。
/// @note CPU の Frustum::IntersectsSphere と同じ式なので、同じ平面と球なら同じ結果になる。
/// @see https://fgiesen.wordpress.com/2010/10/17/view-frustum-culling/ Fabian Giesen «View frustum culling»
bool OutsideFrustum(float4 bounds)
{
    [unroll] for (uint plane = 0; plane < 6; ++plane) {
        if (dot(planes[plane].xyz, bounds.xyz) + planes[plane].w < -bounds.w) return true;
    }
    return false;
}

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= candidateCount) return;
    const Candidate candidate = g_candidates[id.x];
    IndexedArguments args = (IndexedArguments)0;
    args.indexCount = candidate.indexCount;
    // 視錐台の外なら Hi-Z を読まずに落とす。遮蔽の判定は視錐台に残った候補だけ行う。
    bool culled = (flags & MESH_CULL_FRUSTUM) != 0 && OutsideFrustum(candidate.bounds);
    if (!culled && (flags & MESH_CULL_OCCLUSION) != 0) {
        culled = OccludedByHiZ(candidate.bounds.xyz, candidate.extents, viewProjection, size, g_hierarchy);
    }
    args.instanceCount = culled ? 0 : 1;
    g_arguments[id.x] = args;
}
