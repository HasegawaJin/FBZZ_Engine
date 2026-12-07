/// @file    TerrainDrawBinding.cpp
/// @brief   地形パッチの描画呼び出しに共通する束縛と、色・GBuffer 描画のシェーダー・PSO の準備。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainDrawBinding.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Passes/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>

namespace fbzz::renderer {

bool HasTerrainBuffer(ResourceManager& resources, ResourceHandle<BufferTag> handle)
{
    BufferResourceMetadata metadata;
    return resources.Buffers().GetMetadata(handle, metadata) && metadata.live;
}

void BindTerrainStrip(const RenderPassContext& ctx, const RenderTerrainPatch& patch, int lod, DrawCall& call)
{
    if (lod != 0 || ctx.settings.rasterGeometryMode != RasterGeometryMode::TRIANGLE_STRIP
        || !patch.lod0Strip.buffer.IsValid() || patch.lod0Strip.count == 0) {
        return;
    }
    FBZZ_PROFILE_SCOPE("TerrainStrip::Bind");
    call.indexBuffer = patch.lod0Strip.buffer;
    call.indexCount = patch.lod0Strip.count;
    call.topology = PrimitiveTopology::TRIANGLE_STRIP;
    call.stripTriangleCount = patch.indexCountLOD[0] / 3u;
}

void PrepareTerrainColorPipelines(ResourceManager& resources, TerrainRasterResources& terrainRaster)
{
    if (!resources.Get(terrainRaster.terrainShader)) {
        terrainRaster.terrainShader = resources.Shaders().Load("Assets/Shaders/Terrain/Terrain.hlsl");
    }
    if (!resources.Get(terrainRaster.terrainGBufferShader)) {
        terrainRaster.terrainGBufferShader = resources.Shaders().Load("Assets/Shaders/Terrain/TerrainGBuffer.hlsl");
    }
    if (!resources.Get(terrainRaster.terrainPSO)) {
        terrainRaster.terrainPSO = resources.Pipelines().Create({ renderer::RasterizerMode::SOLID,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON });
    }
    if (!resources.Get(terrainRaster.terrainWireframePSO)) {
        terrainRaster.terrainWireframePSO = resources.Pipelines().Create({ renderer::RasterizerMode::WIREFRAME,
            renderer::BlendMode::OPAQUE_BLEND, renderer::DepthMode::DEPTH_ON });
    }
}

} // namespace fbzz::renderer
