/// @file    TerrainShadowCasters.cpp
/// @brief   地形の影の描画 (ライトの視錐台へ描けるチャンクの提出) と、影の PSO の要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRenderPass.hpp>
#include <Graphics/Features/Pipeline/Capture/DirectionalShadowBake.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/Frame/Constants/ObjectConstantsCB.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Frame/RenderData/RenderInputs.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <Graphics/RHI/State/IPipelineState.hpp>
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
    // 影を落とす地形の区画を、指定されたライトの視錐台に対して描く (影の深度テクスチャへ書く) 共通処理。
    // GPU で LOD を選んだ結果 (batch) があればそれを使い、無ければ CPU で LOD を選び、メッシュシェーダーが使えるときはそれで描く。
    // ライト種別・shadow atlas・cascade の選択は ShadowPass 側に閉じ込め、
    // 影のシェーダーと PSO が無ければ描けない。描画データも必要。
    if (!shadowShader.IsValid() || !pipelineState.IsValid()) {
        return;
    }

    const auto scene = ctx.renderInputs;
    if (!scene) {
        return;
    }
    auto& resources = ctx.resources;
    // メッシュシェーダーで描けるか (対応していて、PSO が SOLID であるか) を調べ、使えるならメッシュシェーダー用のシェーダーを用意する。
    const bool terrainMeshlets = lightViewProjection && TerrainMeshletView::IsSupported(ctx);
    const auto* pipeline = terrainMeshlets ? resources.Get(pipelineState) : nullptr;
    const auto meshShader = pipeline && pipeline->GetDesc().rasterizer == RasterizerMode::SOLID
        ? TerrainGpuResources::MeshletShader(resources, TerrainShaderVariant::SHADOW) : ResourceHandle<ShaderTag>{};
    for (size_t index = 0; index < scene->View().terrains.size(); ++index) {
        const auto& input = scene->View().terrains[index];
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }
        // 焼き込み済みの静的な深度を使うときは、その地形を描かない (二重に描かないため)。フィルターで、静的か動的かの一方だけに絞ることもある。
        if (usesBakedStaticDepth && IsDirectionalShadowBakeTerrain(input)) {
            continue;
        }
        if (filter != TerrainShadowCasterFilter::ALL
            && (filter == TerrainShadowCasterFilter::STATIC_ONLY) != IsStaticShadowTerrain(ctx, input)) {
            continue;
        }
        const auto& world = input.constants.worldMatrix;
        // 地形のワールド行列と、法線用の逆転置行列を、オブジェクト定数として書き込む。
        PerObjectCB object{};
        object.world = world;
        object.worldInvTranspose = math::Matrix4::InverseTransposeAffine(world);
        resources.Update(objectCB, &object, sizeof(object));
        TerrainMeshletView meshView;
        if (meshShader.IsValid()) {
            meshView = TerrainMeshletView::Make(meshShader, lightFrustum, world, *lightViewProjection);
        }
        // GPU で LOD を選ぶ描画を使う場合の準備。事前に準備された結果 (batch) があれば、世代とフレームが今のものか確かめて使い、無ければここで GPU の選択を準備する。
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
        // 区画ごとに描く。GPU が選ぶ方式でなければ、ライトの視錐台の外の区画は描かず、LOD は CPU で選ぶ。
        for (const auto& chunk : input.patches) {
                const size_t currentPatch = patchIndex++;
                if (!gpu && !IsTerrainChunkVisible(lightFrustum, world, chunk.aabbMin, chunk.aabbMax)) {
                    continue;
                }

                const int lod = terrain_lod_detail::SelectTerrainLOD(input, chunk, ctx.camera.m_position);
                if (chunk.indexCountLOD[lod] == 0) {
                    continue;
                }

                // 影用の描画コールを組み立てる。メッシュシェーダーで描けるならそれで、そうでなければ GPU 間接描画かトライアングルストリップで描く。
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
    // 事前に準備された GPU の選択結果 (batch) を使って、1 つのビュー (カスケードなど) に対する地形の影を描く。
    SubmitTerrainShadowCastersImpl(ctx, frustum, shadowShader, pipelineState, frameCB, objectCB, &batch, viewIndex,
        receipts, &lightViewProjection, usesBakedStaticDepth, filter);
}

void SubmitTerrainShadowCasters(RenderPassContext& ctx, const math::Frustum& lightFrustum,
    ResourceHandle<ShaderTag> shadowShader, ResourceHandle<PipelineStateTag> pipelineState,
    ResourceHandle<ConstantBufferTag> frameCB, ResourceHandle<ConstantBufferTag> objectCB)
{
    // 準備なしで、地形の影を直接描く。ライトの視錐台だけを渡す簡易な入口。
    SubmitTerrainShadowCastersImpl(ctx, lightFrustum, shadowShader, pipelineState, frameCB, objectCB,
        nullptr, 0, {}, nullptr, false, TerrainShadowCasterFilter::ALL);
}

void RequestTerrainShadowPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx,
    ResourceHandle<PipelineStateTag> pipelineState, std::span<const ResourceHandle<RenderTargetTag>> targets)
{
    // 地形の影の描画で使う PSO を、影の描き込み先ごとに要求する。メッシュシェーダー経路は、PSO が SOLID のときだけ使う。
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
