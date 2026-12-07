/// @file    TerrainGpuSelection.cpp
/// @brief   地形パッチの GPU 間接描画 (LOD と視錐台の GPU 選択) の準備と、描画呼び出しへの束縛。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainGpuSelection.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainLodSelection.hpp"
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/ComputeCall.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <algorithm>
#include <cmath>
#include <vector>

namespace fbzz::renderer {

bool UsesGpuIndirectTerrain(const RenderPassContext& ctx)
{
    return ctx.frustumCullingEnabled && !ctx.occlusionCullingEnabled
        && (ctx.settings.geometryDrawMode == GeometryDrawMode::GPU_INDIRECT
            || ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER);
}

/// @note The viewing camera controls LOD in color and shadow passes; only visibility uses the light frustum.
bool PrepareTerrainGpu(RenderPassContext& ctx, const RenderTerrainInput& input,
    const math::Frustum& frustum, GpuGeometryDispatch& output, bool selection, ComputeCall* deferred)
{
    if ((ctx.settings.geometryDrawMode != GeometryDrawMode::GPU_INDIRECT
        && ctx.settings.geometryDrawMode != GeometryDrawMode::MESH_SHADER) || !ctx.renderer.SupportsIndirectDraw()
        || input.patches.empty() || !ctx.resources.Get(input.gpuHeights)
        || !ctx.resources.Get(input.gpuPatches)
        || (deferred ? !HasTerrainBuffer(ctx.resources, input.gpuIndices) : !ctx.resources.Get(input.gpuIndices))) {
        return false;
    }
    // All visible and shadow variants must be ready before selecting a GPU LOD for either pass.
    for (const auto variant : {TerrainShaderVariant::COLOR, TerrainShaderVariant::GBUFFER, TerrainShaderVariant::SHADOW}) {
        if (!ctx.resources.Get(TerrainGpuResources::GpuShader(ctx.resources, variant))) {
            return false;
        }
    }
    GpuGeometrySelectionView view;
    for (int i = 0; i < math::Frustum::PLANE_COUNT; ++i) {
        const auto& plane = frustum.GetPlane(i);
        view.frustumPlanes[i] = {plane.normal.x, plane.normal.y, plane.normal.z, plane.distance};
    }
    const float projectionScale = std::abs(ctx.camera.GetProjectionMatrix().m[1][1])
        * static_cast<float>(std::max(ctx.height, 1u)) * 0.5f;
    view.cameraAndProjectionScale = {ctx.camera.m_position.x, ctx.camera.m_position.y,
        ctx.camera.m_position.z, projectionScale};
    view.projectionMetrics = {projectionScale, 16.0f, std::max(ctx.camera.m_near, 0.001f),
        ctx.camera.m_projection == ProjectionMode::Orthographic ? 1.0f : 0.0f};
    const auto& world = input.constants.worldMatrix;
    // The Frobenius norm bounds stretch under nonuniform scale, negative scale and shear.
    const float stretch = std::sqrt(world.m[0][0]*world.m[0][0] + world.m[0][2]*world.m[0][2]
        + world.m[1][0]*world.m[1][0] + world.m[1][2]*world.m[1][2]
        + world.m[2][0]*world.m[2][0] + world.m[2][2]*world.m[2][2]);
    std::vector<GpuGeometryCandidate> candidates;
    candidates.reserve(input.patches.size());
    static_assert(TERRAIN_LOD_STEPS.size() <= kGpuGeometryMaxLods);
    for (const auto& patch : input.patches) {
        const auto bounds = terrain_lod_detail::TerrainWorldBounds(world, patch.aabbMin, patch.aabbMax);
        GpuGeometryCandidate candidate;
        candidate.boundsMin = {bounds[0].x, bounds[0].y, bounds[0].z, 0};
        candidate.boundsMax = {bounds[1].x, bounds[1].y, bounds[1].z, 0};
        candidate.lodCount = 1;
        if (!selection && !terrain_lod_detail::PreserveFiberTerrainDetail(input, patch, ctx.camera.m_position)) {
            candidate.lodCount = static_cast<uint32_t>(TERRAIN_FAR_LOD_INDEX);
            if (input.farLodDistance > 0.0f && terrain_lod_detail::UseFarTerrainLOD(input, patch,
                terrain_lod_detail::TerrainLODDistanceSquared(input, patch, ctx.camera.m_position))) {
                ++candidate.lodCount;
            }
        }
        for (uint32_t lod = 0; lod < candidate.lodCount; ++lod) {
            candidate.lods[lod] = {patch.indexCountLOD[lod], patch.gpuStartIndexLOD[lod], 0,
                patch.gpuPatch.columns * patch.gpuPatch.rows,
                std::max(patch.gpuPatch.cellSize * stretch * static_cast<float>(TERRAIN_LOD_STEPS[lod]), 0.0001f), {}};
        }
        candidates.push_back(candidate);
    }
    auto& service = TerrainGpuResources::Selection(ctx.resources);
    if (deferred) {
        return service.PrepareDispatch(ctx.renderer, ctx.resources, view, candidates,
            input.gpuIndexCount, input.gpuVertexCapacity, *deferred, output);
    }
    return service.Prepare(ctx.renderer, ctx.resources, view, candidates,
        input.gpuIndexCount, input.gpuVertexCapacity, output);
}

void BindTerrainGpu(DrawCall& call, const RenderTerrainInput& input,
    const GpuGeometryDispatch& dispatch, size_t patchIndex, ResourceHandle<ShaderTag> shader)
{
    call.vertexBuffer = {};
    call.indexBuffer = input.gpuIndices;
    call.shader = shader;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = input.gpuHeights;
    call.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = input.gpuPatches;
    call.indirectArguments = dispatch.indirectArguments;
    call.indirectArgumentOffset = dispatch.indirectArgumentOffset + patchIndex * kGpuGeometryIndexedArgumentStride;
    call.indirectInstanceOffset = true;
}

} // namespace fbzz::renderer
