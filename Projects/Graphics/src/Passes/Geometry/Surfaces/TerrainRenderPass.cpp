/// @file    TerrainRenderPass.cpp
/// @brief   地形の色・GBuffer 描画 (IRenderPass 実装)。影・深度先行・選択マスク・遮蔽用ラスタは別ファイル。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Passes/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Passes/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Passes/Geometry/CullStatsRollback.hpp>
#include <Graphics/Passes/Geometry/ForwardShadingBindings.hpp>
#include <Graphics/Passes/Geometry/ViewOcclusion.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/Constants/TerrainConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <Graphics/Renderer/View/RenderPassNames.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <optional>
#include "../GeometryPipelineRequests.hpp"
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"

namespace fbzz::renderer {

std::string_view TerrainRenderPass::Name() const
{
    return m_mode == TerrainDrawMode::GBuffer ? passname::TERRAIN_GBUFFER : passname::TERRAIN_FORWARD;
}

void TerrainRenderPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    // 影と Cookie の束縛は GBuffer / Forward で分岐していない (Execute の t13 / t28 / t31)。
    // 以前は Deferred のときだけ申告から抜けていて、依存辺が張られないまま
    // «同じ GBuffer を書く DeferredGBuffer が先に走るから» という偶然で順序が保たれていた。
    builder.Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP).Read(resname::LIGHT_COOKIE_ATLAS);

    // GBuffer へ書けば DeferredLighting/GTAO/SSAO/SSR/ContactShadows に地形が含まれる。
    // Forward では HDR へ直接ライティング結果を描く。
    const std::string_view target = m_mode == TerrainDrawMode::GBuffer ? resname::GBUFFER : resname::HDR;
    builder.ReadWrite(target).SetAutoTarget(target);
    if (m_mode == TerrainDrawMode::Forward && ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

void TerrainRenderPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs || ctx.renderInputs->View().terrains.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    PrepareTerrainColorPipelines(resources, terrainRaster);
    const bool gbuffer = m_mode == TerrainDrawMode::GBuffer;
    const auto target = ctx.resourceRegistry.Target(gbuffer ? resname::GBUFFER : resname::HDR);
    const auto shader = gbuffer ? terrainRaster.terrainGBufferShader : terrainRaster.terrainShader;
    const auto state = ctx.settings.IsWireframe() ? terrainRaster.terrainWireframePSO : terrainRaster.terrainPSO;
    // 通常の索引描画。最も細かい LOD だけストリップで描く設定もある。
    RequestDrawPipeline(sink, shader, state, target);
    if (ctx.settings.rasterGeometryMode == RasterGeometryMode::TRIANGLE_STRIP) {
        PipelineRequest strip;
        strip.shader = shader;
        strip.pipelineState = state;
        strip.target = target;
        strip.topology = PrimitiveTopology::TRIANGLE_STRIP;
        sink.Add(strip);
    }

    // メッシュシェーダー経路と GPU 間接描画経路 (Execute の選択と同じ条件)。
    const auto variant = gbuffer ? TerrainShaderVariant::GBUFFER : TerrainShaderVariant::COLOR;
    if (TerrainMeshletView::IsSupported(ctx)) {
        PipelineRequest meshlet;
        meshlet.shader = TerrainGpuResources::MeshletShader(resources, variant);
        meshlet.pipelineState = state;
        meshlet.target = target;
        meshlet.meshShader = true;
        sink.Add(meshlet);
    }
    else if (UsesGpuIndirectTerrain(ctx)) {
        RequestDrawPipeline(sink, TerrainGpuResources::GpuShader(resources, variant), state, target);
    }
}

void TerrainRenderPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // 描き先の束縛は Setup の SetAutoTarget が済ませている。

    // Forward + GBuffer 前段では地形が GBuffer と Forward の 2 回走る。チャンクの統計は Forward 側だけで数える。
    std::optional<CullStatsRollback> rollback;
    if (m_mode == TerrainDrawMode::GBuffer && !ctx.isDeferred) {
        rollback.emplace(ctx);
    }

    // エイリアス: TerrainRenderSystem の旧シグネチャ変数名を ctx から引く
    renderer::IRenderer&       renderer            = ctx.renderer;
    renderer::ResourceManager& resources           = ctx.resources;
    const renderer::Camera&    camera              = ctx.camera;
    const renderer::RenderSettings* settings       = &ctx.settings;
    auto shadowDepthTexture = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::SHADOW_MAP));
    auto shadowCB           = ctx.handles.shadowCB;
    auto lightCB            = ctx.handles.lightCB;

    auto& terrainRaster = resources.Lifetime().AcquireOwnedSystem<TerrainRasterResources>();
    PrepareTerrainColorPipelines(resources, terrainRaster);
    if (!resources.Get(terrainRaster.terrainCameraCB)) {
        terrainRaster.terrainCameraCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    }
    if (!resources.Get(terrainRaster.terrainObjectCB)) {
        terrainRaster.terrainObjectCB = resources.Buffers().CreateConstant(sizeof(TerrainObjectCB));
    }
    const auto terrainShader = terrainRaster.terrainShader;
    const auto terrainGBufferShader = terrainRaster.terrainGBufferShader;
    const auto terrainPSO = terrainRaster.terrainPSO;
    const auto terrainWireframePSO = terrainRaster.terrainWireframePSO;
    const auto cameraCBH = terrainRaster.terrainCameraCB;
    const auto terrainCBH = terrainRaster.terrainObjectCB;
    // TAA ジッターを地形にも乗せる。乗せないと地形だけ AA されないうえ、b0 経由で描く
    // 他の不透明物とサブピクセル単位でずれた深度になり、TAA の再投影が濁る。
    const math::Matrix4 jitteredProj =
        MakeJitteredProjection(camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
    const math::Matrix4 jitteredVP = jitteredProj * camera.GetViewMatrix();

    {
        // 他パスと同じ組み立てを使う。jitteredProj / jitteredVP と同じ式なので値は変わらない。
        const PerFrameCB camData =
            MakeCameraFrameCB(camera, ctx.taaJitterNdcX, ctx.taaJitterNdcY);
        resources.Update(cameraCBH, &camData, sizeof(camData));
    }

    const math::Frustum frustum = math::Frustum::FromViewProjection(jitteredVP);
    if (!ctx.renderInputs) {
        return;
    }
    const bool terrainMeshlets = TerrainMeshletView::IsSupported(ctx);
    const auto variant = m_mode == TerrainDrawMode::GBuffer ? TerrainShaderVariant::GBUFFER : TerrainShaderVariant::COLOR;
    const auto meshShader = terrainMeshlets ? TerrainGpuResources::MeshletShader(resources, variant) : ResourceHandle<ShaderTag>{};
    for (const auto& input : ctx.renderInputs->View().terrains) {
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        auto terrainCBData = input.constants;
        terrainCBData.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        terrainCBData.wvpMatrix = jitteredVP * world;
        resources.Update(terrainCBH, &terrainCBData, sizeof(terrainCBData));
        auto meshView = TerrainMeshletView::Make(meshShader, frustum, world, jitteredVP);
        // The depth prepass and CPU proof use the same indexed terrain LOD as the color pass.
        const auto gpuShader = !terrainMeshlets && UsesGpuIndirectTerrain(ctx)
            ? TerrainGpuResources::GpuShader(resources, variant) : ResourceHandle<ShaderTag>{};
        GpuGeometryDispatch gpuDispatch;
        const bool gpu = resources.Get(gpuShader)
            && PrepareTerrainGpu(ctx, input, frustum, gpuDispatch);
        size_t patchIndex = 0;
        for (const auto& chunk : input.patches) {
                const size_t currentPatch = patchIndex++;
                // 地形チャンクはそれぞれ独立にカリングされる描画候補なので、
                // メッシュと同じ粒度で統計に数える。
                ++ctx.statsTotalObjects;
                // カメラの Frustum Culling を切っている間はチャンクも落とさない。
                // メッシュだけ全部出て地形だけ消えると、切り分けの道具として成立しない。
                if (ctx.frustumCullingEnabled &&
                    !IsTerrainChunkVisible(frustum, world, chunk.aabbMin, chunk.aabbMax)) {
                    ++ctx.statsFrustumCulled;
                    if (!gpu) {
                        continue;
                    }
                }

                if (IsViewAabbOccluded(ctx, world, chunk.aabbMin, chunk.aabbMax)) {
                    ++ctx.statsOcclusionCulled;
                    continue;
                }

                const int lod = terrain_lod_detail::SelectTerrainLOD(input, chunk, camera.m_position);
                // 全セルが穴のチャンクはインデックスが 0 本。
                if (chunk.indexCountLOD[lod] == 0) {
                    continue;
                }

                renderer::DrawCall call;
                call.vertexBuffer  = chunk.vertexBuffer;
                call.indexBuffer   = chunk.indexBufferLOD[lod];
                // Deferred: GBuffer 書き込みシェーダ。Forward: 自前ライティングシェーダ。
                call.shader        = m_mode == TerrainDrawMode::GBuffer ? terrainGBufferShader
                                                                        : terrainShader;
                call.pipelineState = (settings && settings->IsWireframe()) ? terrainWireframePSO : terrainPSO;
                call.indexCount    = chunk.indexCountLOD[lod];
                call.layer         = renderer::RenderLayer::OPAQUE_LAYER;
                call.topology      = renderer::PrimitiveTopology::TRIANGLE_LIST;

                call.constantBuffers[cb::CAMERA] = cameraCBH;
                call.constantBuffers[cb::OBJECT] = terrainCBH;
                call.constantBuffers[cb::LIGHT] = lightCB;
                call.constantBuffers[cb::SHADOW] = shadowCB;
                // b8: 画面空間 AO / 接触影の強度。Forward の地形がこれを読む。
                call.constantBuffers[cb::ADVANCED_GRAPHICS] = ctx.handles.advancedGraphicsCB;
                BindForwardShadingResources(call, ctx);
                if (m_mode == TerrainDrawMode::Forward) {
                    call.textures[srv::IBL_IRRADIANCE] = ctx.handles.iblIrradiance;
                    call.textures[srv::IBL_PREFILTER] = ctx.handles.iblPrefilter;
                    call.textures[srv::IBL_BRDF_LUT] = ctx.handles.iblBrdfLut;
                }

                call.textures[srv::TERRAIN_SPLAT_INDICES]  = input.splatIndices;
                call.textures[srv::TERRAIN_SPLAT_WEIGHTS]  = input.splatWeights;
                call.textures[srv::TERRAIN_SHADOW] = shadowDepthTexture;

                if (meshView.Bind(resources, call)) {
                    FBZZ_PROFILE_SCOPE("TerrainMeshlet::Submit");
                    SubmitCounted(ctx, call);
                } else {
                    if (gpu) {
                        BindTerrainGpu(call, input, gpuDispatch, currentPatch, gpuShader);
                    }
                    else {
                        BindTerrainStrip(ctx, chunk, lod, call);
                    }
                    SubmitCounted(ctx, call);
                }
        }
    }
}

} // namespace fbzz::renderer
