/// @file    TerrainOccluderDepth.cpp
/// @brief   GPU 遮蔽用に地形を深度だけで先行描画する。使う PSO の要求も同じファイルで揃える。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Passes/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Passes/Geometry/ViewOcclusion.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include "../GeometryPipelineRequests.hpp"
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainLodSelection.hpp"

namespace fbzz::renderer {

bool DrawTerrainOccluderDepth(RenderPassContext& ctx)
{
    const auto scene = ctx.renderInputs;
    if (!ctx.gpuOcclusionTerrain || !scene || scene->View().terrains.empty()) {
        return false;
    }
    auto& resources = ctx.resources;
    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    auto& colorShader = ctx.isDeferred ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader;
    if (!resources.Get(colorShader)) {
        colorShader = resources.Shaders().Load(ctx.isDeferred ? "Assets/Shaders/Terrain/TerrainGBuffer.hlsl"
            : "Assets/Shaders/Terrain/Terrain.hlsl");
    }
    if (!resources.Get(terrainRaster.terrainDepthShader)) {
        terrainRaster.terrainDepthShader = resources.Shaders().Load("Assets/Shaders/Terrain/TerrainDepth.hlsl");
    }
    if (!resources.Get(terrainRaster.terrainPSO)) {
        terrainRaster.terrainPSO = resources.Pipelines().Create({RasterizerMode::SOLID, BlendMode::OPAQUE_BLEND, DepthMode::DEPTH_ON});
    }
    if (!resources.Get(terrainRaster.terrainObjectCB)) {
        terrainRaster.terrainObjectCB = resources.Buffers().CreateConstant(sizeof(TerrainObjectCB));
    }
    if (!resources.Get(colorShader) || !resources.Get(terrainRaster.terrainDepthShader)
        || !resources.Get(terrainRaster.terrainPSO) || !resources.Get(terrainRaster.terrainObjectCB)) {
        return false;
    }

    const auto viewProjection = MakeJitteredProjection(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY)
        * ctx.camera.GetViewMatrix();
    const auto frustum = math::Frustum::FromViewProjection(viewProjection);
    bool submitted = false;
    for (const auto& input : scene->View().terrains) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        auto constants = input.constants;
        const auto& world = constants.worldMatrix;
        constants.wvpMatrix = viewProjection * world;
        resources.Update(terrainRaster.terrainObjectCB, &constants, sizeof(constants));
        for (const auto& patch : input.patches) {
            if (!IsViewOcclusionCurrent(ctx)) {
                return false;
            }
            if (ctx.frustumCullingEnabled && !IsTerrainChunkVisible(frustum, world, patch.aabbMin, patch.aabbMax)) {
                continue;
            }
            if (IsViewAabbOccluded(ctx, world, patch.aabbMin, patch.aabbMax)) {
                continue;
            }
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, ctx.camera.m_position);
            if (patch.indexCountLOD[lod] == 0) {
                continue;
            }
            DrawCall draw;
            draw.vertexBuffer = patch.vertexBuffer;
            draw.indexBuffer = patch.indexBufferLOD[lod];
            draw.indexCount = patch.indexCountLOD[lod];
            draw.shader = terrainRaster.terrainDepthShader;
            draw.pipelineState = terrainRaster.terrainPSO;
            draw.constantBuffers[cb::OBJECT] = terrainRaster.terrainObjectCB;
            BindTerrainStrip(ctx, patch, lod, draw);
            if (HasTerrainBuffer(resources, draw.vertexBuffer) && HasTerrainBuffer(resources, draw.indexBuffer)) {
                SubmitCounted(ctx, draw);
                submitted = true;
            }
        }
    }
    return submitted;
}

void RequestTerrainOccluderPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<RenderTargetTag> target)
{
    if (!target.IsValid() || !ctx.gpuOcclusionTerrain || !ctx.renderInputs || ctx.renderInputs->View().terrains.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    PrepareTerrainColorPipelines(resources, terrainRaster);
    if (!resources.Get(terrainRaster.terrainDepthShader)) {
        terrainRaster.terrainDepthShader = resources.Shaders().Load("Assets/Shaders/Terrain/TerrainDepth.hlsl");
    }
    RequestDrawPipeline(sink, terrainRaster.terrainDepthShader, terrainRaster.terrainPSO, target);
    if (ctx.settings.rasterGeometryMode == RasterGeometryMode::TRIANGLE_STRIP) {
        PipelineRequest strip;
        strip.shader = terrainRaster.terrainDepthShader;
        strip.pipelineState = terrainRaster.terrainPSO;
        strip.target = target;
        strip.topology = PrimitiveTopology::TRIANGLE_STRIP;
        sink.Add(strip);
    }
}

} // namespace fbzz::renderer
