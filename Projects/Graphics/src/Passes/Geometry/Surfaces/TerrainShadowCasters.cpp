/// @file    TerrainShadowCasters.cpp
/// @brief   地形の影の描画 (ライトの視錐台へ描けるチャンクの提出) と、影の PSO の要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Pipeline/Resources/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/RenderData/RenderInputs.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include "../GeometryPipelineRequests.hpp"
#include "TerrainChunkCulling.hpp"
#include "TerrainDrawBinding.hpp"
#include "TerrainGpuResources.hpp"
#include "TerrainGpuSelection.hpp"
#include "TerrainLodSelection.hpp"
#include "TerrainMeshletView.hpp"
#include "TerrainShadowBatch.hpp"

namespace fbzz::renderer {

namespace {
void SubmitTerrainShadowCastersImpl(
    RenderPassContext&                            ctx,
    const math::Frustum&                          lightFrustum,
    renderer::ResourceHandle<renderer::ShaderTag> shadowShader,
    renderer::ResourceHandle<renderer::PipelineStateTag> pipelineState,
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB,
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB,
    const PreparedTerrainShadowBatch* batch, size_t viewIndex, std::span<const uint8_t> receipts,
    const math::Matrix4* lightViewProjection, bool usesBakedStaticDepth, TerrainShadowCasterFilter filter)
{
    // ライト種別・shadow atlas・cascade の選択は ShadowPass 側に閉じ込め、
    // こちらは「指定されたライト視錐台へ描けるチャンクを提出する」だけにする。
    if (!shadowShader.IsValid() || !pipelineState.IsValid()) {
        return;
    }

    const auto scene = ctx.renderInputs;
    if (!scene) {
        return;
    }
    auto& resources = ctx.resources;
    const bool terrainMeshlets = lightViewProjection && TerrainMeshletView::IsSupported(ctx);
    const auto* pipeline = terrainMeshlets ? resources.Get(pipelineState) : nullptr;
    const auto meshShader = pipeline && pipeline->GetDesc().rasterizer == RasterizerMode::SOLID
        ? TerrainGpuResources::MeshletShader(resources, TerrainShaderVariant::SHADOW) : ResourceHandle<ShaderTag>{};
    for (size_t index = 0; index < scene->View().terrains.size(); ++index) {
        const auto& input = scene->View().terrains[index];
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        if (usesBakedStaticDepth && IsDirectionalShadowBakeTerrain(input)) {
            continue;
        }
        if (filter != TerrainShadowCasterFilter::ALL
            && (filter == TerrainShadowCasterFilter::STATIC_ONLY) != IsStaticShadowTerrain(ctx, input)) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        PerObjectCB object{};
        object.world = world;
        object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        resources.Update(objectCB, &object, sizeof(object));
        TerrainMeshletView meshView;
        if (meshShader.IsValid()) {
            meshView = TerrainMeshletView::Make(meshShader, lightFrustum, world, *lightViewProjection);
        }
        ResourceHandle<ShaderTag> gpuShader;
        GpuGeometryDispatch gpuDispatch;
        bool gpu = false;
        if (!terrainMeshlets && UsesGpuIndirectTerrain(ctx)) {
            if (!batch) {
                gpuShader = TerrainGpuResources::GpuShader(resources, TerrainShaderVariant::SHADOW);
                gpu = resources.Get(gpuShader) && PrepareTerrainGpu(ctx, input, lightFrustum, gpuDispatch);
            } else if (batch->scene == scene && batch->resourceEpoch.IsCurrent(resources)
                && batch->resourceFrame == resources.Lifetime().FrameStamp()) {
                const size_t entry = viewIndex * scene->View().terrains.size() + index;
                if (entry < batch->sets.size()) {
                    const auto& prepared = batch->sets[entry];
                    gpuShader = prepared.shader;
                    gpuDispatch = prepared.dispatch;
                    gpu = prepared.commandIndex < receipts.size() && receipts[prepared.commandIndex]
                        && resources.Get(gpuShader) && resources.Get(gpuDispatch.indirectArguments)
                        && resources.Get(input.gpuHeights) && resources.Get(input.gpuPatches)
                        && HasTerrainBuffer(resources, input.gpuIndices);
                }
            }
        }
        size_t patchIndex = 0;
        for (const auto& chunk : input.patches) {
                const size_t currentPatch = patchIndex++;
                if (!gpu && !IsTerrainChunkVisible(lightFrustum, world, chunk.aabbMin, chunk.aabbMax)) {
                    continue;
                }

                const int lod = terrain_lod_detail::SelectTerrainLOD(input, chunk, ctx.camera.m_position);
                if (chunk.indexCountLOD[lod] == 0) {
                    continue;
                }

                renderer::DrawCall dc;
                dc.vertexBuffer       = chunk.vertexBuffer;
                dc.indexBuffer        = chunk.indexBufferLOD[lod];
                dc.indexCount         = chunk.indexCountLOD[lod];
                dc.shader             = shadowShader;
                dc.pipelineState      = pipelineState;
                dc.layer              = renderer::RenderLayer::OPAQUE_LAYER;
                dc.topology           = renderer::PrimitiveTopology::TRIANGLE_LIST;
                dc.constantBuffers[cb::CAMERA] = frameCB;
                dc.constantBuffers[cb::OBJECT] = objectCB;
                if (meshView.Bind(resources, dc)) {
                    FBZZ_PROFILE_SCOPE("TerrainMeshlet::Submit");
                    SubmitCountedShadow(ctx, dc);
                } else {
                    if (gpu) {
                        BindTerrainGpu(dc, input, gpuDispatch, currentPatch, gpuShader);
                    }
                    else {
                        BindTerrainStrip(ctx, chunk, lod, dc);
                    }
                    SubmitCountedShadow(ctx, dc);
                }
        }
    }
}
} // namespace

void SubmitTerrainShadowBatchView(RenderPassContext& ctx, const math::Frustum& frustum,
    const math::Matrix4& lightViewProjection,
    ResourceHandle<ShaderTag> shadowShader, ResourceHandle<PipelineStateTag> pipelineState,
    ResourceHandle<ConstantBufferTag> frameCB, ResourceHandle<ConstantBufferTag> objectCB,
    const PreparedTerrainShadowBatch& batch, size_t viewIndex, std::span<const uint8_t> receipts,
    bool usesBakedStaticDepth, TerrainShadowCasterFilter filter)
{
    SubmitTerrainShadowCastersImpl(ctx, frustum, shadowShader, pipelineState, frameCB, objectCB, &batch, viewIndex,
        receipts, &lightViewProjection, usesBakedStaticDepth, filter);
}

void SubmitTerrainShadowCasters(RenderPassContext& ctx, const math::Frustum& lightFrustum,
    ResourceHandle<ShaderTag> shadowShader, ResourceHandle<PipelineStateTag> pipelineState,
    ResourceHandle<ConstantBufferTag> frameCB, ResourceHandle<ConstantBufferTag> objectCB)
{
    SubmitTerrainShadowCastersImpl(ctx, lightFrustum, shadowShader, pipelineState, frameCB, objectCB,
        nullptr, 0, {}, nullptr, false, TerrainShadowCasterFilter::ALL);
}

void RequestTerrainShadowPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<PipelineStateTag> pipelineState, std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    if (!ctx.renderInputs || ctx.renderInputs->View().terrains.empty()) {
        return;
    }
    auto& resources = ctx.resources;
    // メッシュシェーダー経路は SOLID の PSO 記述のときだけ使う (SubmitTerrainShadowCastersImpl の選択と同じ)。
    const auto* pipeline = resources.Get(pipelineState);
    const bool solid = pipeline && pipeline->GetDesc().rasterizer == RasterizerMode::SOLID;
    ResourceHandle<ShaderTag> meshletShader;
    ResourceHandle<ShaderTag> gpuShader;
    if (TerrainMeshletView::IsSupported(ctx) && solid) {
        meshletShader = TerrainGpuResources::MeshletShader(resources, TerrainShaderVariant::SHADOW);
    }
    if (UsesGpuIndirectTerrain(ctx)) {
        gpuShader = TerrainGpuResources::GpuShader(resources, TerrainShaderVariant::SHADOW);
    }
    for (const auto target : targets) {
        if (!target.IsValid()) {
            continue;
        }
        RequestDrawPipeline(sink, gpuShader, pipelineState, target);
        if (meshletShader.IsValid()) {
            PipelineRequest meshlet;
            meshlet.shader = meshletShader;
            meshlet.pipelineState = pipelineState;
            meshlet.target = target;
            meshlet.meshShader = true;
            sink.Add(meshlet);
        }
    }
}

} // namespace fbzz::renderer
