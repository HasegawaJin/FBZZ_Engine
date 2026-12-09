/// @file    TerrainOccluderDepth.cpp
/// @brief   GPU 遮蔽用に地形を深度だけで先行描画する。使う PSO の要求も同じファイルで揃える。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>
#include <Graphics/Frame/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
#include "../GeometryPipelineRequests.hpp"
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainLodSelection.hpp"

namespace fbzz::renderer {

namespace {

/// @brief 遮蔽用の地形深度に使うシェーダー・PSO・オブジェクト定数バッファを、無ければ作る。1 つでも欠けたら false。
bool PrepareOccluderResources(const RenderViewInputs& ctx, TerrainRasterResources& terrainRaster)
{
    auto& resources = ctx.resources;
    // 地形の色用のシェーダー (Deferred なら GBuffer 用)・深度用のシェーダー・PSO・オブジェクト定数バッファを、無ければここで作る。1 つでも欠けたら描かない。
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
    return resources.Get(colorShader) && resources.Get(terrainRaster.terrainDepthShader)
        && resources.Get(terrainRaster.terrainPSO) && resources.Get(terrainRaster.terrainObjectCB);
}

/// @brief 区画 1 つぶんの深度専用の描画コールを組み立てて提出する。バッファが有効なときだけ提出し、提出したら true。
bool SubmitOccluderPatch(const RenderViewInputs& ctx, RenderPassOutputs& out, const TerrainRasterResources& terrainRaster,
    const auto& patch, int lod)
{
    DrawCall draw;
    draw.vertexBuffer = patch.vertexBuffer;
    draw.indexBuffer = patch.indexBufferLOD[lod];
    draw.indexCount = patch.indexCountLOD[lod];
    draw.shader = terrainRaster.terrainDepthShader;
    draw.pipelineState = terrainRaster.terrainPSO;
    draw.constantBuffers[cb::OBJECT] = terrainRaster.terrainObjectCB;
    BindTerrainStrip(ctx, patch, lod, draw);
    if (!HasTerrainBuffer(ctx.resources, draw.vertexBuffer) || !HasTerrainBuffer(ctx.resources, draw.indexBuffer)) {
        return false;
    }
    SubmitCounted(ctx, out, draw);
    return true;
}

} // namespace

bool DrawTerrainOccluderDepth(const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // GPU の遮蔽判定に使う深度として、地形を深度だけ描く。地形は大きな遮蔽物になるので、他の物を隠すかの判定の元になる。
    // 1 つでも描けたら真を返す。
    const auto scene = ctx.renderInputs;
    if (!ctx.gpuOcclusionTerrain || !scene || scene->View().terrains.empty()) {
        return false;
    }
    auto& resources = ctx.resources;
    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    if (!PrepareOccluderResources(ctx, terrainRaster)) {
        return false;
    }

    // 本描画と同じジッター (TAA のための微小なずれ) を含むビュー射影行列を作る。深度が本描画とずれないようにするため。続いて視錐台を作る。
    const auto viewProjection = MakeJitteredProjection(ctx.camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY)
        * ctx.camera.GetViewMatrix();
    const auto frustum = math::Frustum::FromViewProjection(viewProjection);
    bool submitted = false;
    // 地形ごとに、WVP 行列 (ワールド・ビュー・射影の合成) を定数バッファへ書き込み、区画 (パッチ) ごとに描く。
    for (const auto& input : scene->View().terrains) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        auto constants = input.constants;
        const auto& world = constants.worldMatrix;
        constants.wvpMatrix = viewProjection * world;
        resources.Update(terrainRaster.terrainObjectCB, &constants, sizeof(constants));
        for (const auto& patch : input.patches) {
            // 遮蔽用の深度の準備が古くなったら、続けても意味がないので、途中でやめる。
            if (!IsViewOcclusionCurrent(ctx)) {
                return false;
            }
            // 視錐台の外の区画と、すでに手前の物に隠れている区画は描かない。
            if (ctx.frustumCullingEnabled && !IsTerrainChunkVisible(frustum, world, patch.aabbMin, patch.aabbMax)) {
                continue;
            }
            if (IsViewAabbOccluded(ctx, world, patch.aabbMin, patch.aabbMax)) {
                continue;
            }
            // カメラとの距離から、区画の LOD (詳細度) を選ぶ。インデックスの無い LOD は飛ばす。
            const int lod = terrain_lod_detail::SelectTerrainLOD(input, patch, ctx.camera.m_position);
            if (patch.indexCountLOD[lod] == 0) {
                continue;
            }
            // 深度専用の描画コールを組み立てて提出する。バッファが有効なときだけ提出する (解放済みを描かないため)。
            submitted |= SubmitOccluderPatch(ctx, out, terrainRaster, patch, lod);
        }
    }
    return submitted;
}

void RequestTerrainOccluderPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx,
    ResourceHandle<RenderTargetTag> target)
{
    // 地形の遮蔽用の深度を描く PSO を要求する。ストリップ描画のときは、トライアングルストリップ用の PSO も要求する。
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
