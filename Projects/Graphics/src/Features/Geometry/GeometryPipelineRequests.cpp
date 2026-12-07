/// @file    GeometryPipelineRequests.cpp
/// @brief   Forward / GBuffer のメッシュ描画が引く PSO を、描画の前に要求する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "GeometryPipelineRequests.hpp"

#include "RenderScenePassHelpers.hpp"
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawHelpers.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Materials/Material.hpp>

namespace fbzz::renderer {

namespace {

/// @brief 材質の PSO 記述 (MaterialPipeline と同じ規則) を返す。
ResourceHandle<PipelineStateTag> MaterialPsoDesc(const RenderPassContext& ctx, const RenderMaterial& material)
{
    return GetOrCreateMaterialPSO(ctx.resources, material.capabilities.blend, material.doubleSided, material.depthBias,
                                  material.depthBiasSlope, ctx.settings.IsWireframe());
}

/// @brief 材質の PSO 記述 (MaterialPipeline と同じ規則) を引いて要求を足す。
void AddMaterialRequest(PipelineRequestSink& sink, const RenderPassContext& ctx, const RenderMaterial& material,
                        ResourceHandle<ShaderTag> shader, ResourceHandle<RenderTargetTag> target)
{
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = MaterialPsoDesc(ctx, material);
    request.target = target;
    sink.Add(request);
}

} // namespace

void RequestDrawPipeline(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                         ResourceHandle<PipelineStateTag> pipelineState, ResourceHandle<RenderTargetTag> target)
{
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = pipelineState;
    request.target = target;
    sink.Add(request);
}

void RequestDrawPipelineWithLayout(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                                   ResourceHandle<PipelineStateTag> pipelineState, const PipelineTargetLayout& layout)
{
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = pipelineState;
    request.layout = layout;
    sink.Add(request);
}

void RequestForwardRoutePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx, GeometryRoute route,
                                  bool waterfalls)
{
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    const auto target = ctx.resourceRegistry.Target(resname::HDR);
    const auto objects = input.Objects();
    const auto addObject = [&](const RenderObject& object) {
        if ((object.waterfallFarIndexStart != 0) != waterfalls || !object.colorEligible || !MatchesView(ctx, object)) {
            return;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()
                || ResolveGeometryRoute(item.material.capabilities, ctx.isDeferred) != route) {
                continue;
            }
            AddMaterialRequest(sink, ctx, item.material, item.material.shader, target);
        }
    };
    if (!waterfalls) {
        for (const auto& object : objects) {
            addObject(object);
        }
        return;
    }
    for (const auto index : input.View().waterfallObjects) {
        if (index < objects.size()) {
            addObject(objects[index]);
        }
    }
}

void RequestForwardOpaquePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx)
{
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    const auto target = ctx.resourceRegistry.Target(resname::HDR);
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        if (!object.skinned && !HasColorGeometry(input.items[object.firstItem])) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!HasColorGeometry(item) || !item.material.valid || !item.material.shader.IsValid()) {
                continue;
            }
            if (ResolveGeometryRoute(item.material.capabilities, false) == GeometryRoute::ForwardTransparent) {
                continue;
            }
            AddMaterialRequest(sink, ctx, item.material, item.material.shader, target);
        }
    }
}

void RequestGBufferPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx)
{
    if (!ctx.renderInputs) {
        return;
    }
    const auto& input = *ctx.renderInputs;
    const auto& handles = ctx.handles;
    const auto target = ctx.resourceRegistry.Target(resname::GBUFFER);
    const bool meshlets = ctx.settings.geometryDrawMode == GeometryDrawMode::MESH_SHADER && ctx.renderer.SupportsMeshShaders();
    for (const auto& object : input.Objects()) {
        if (!object.colorEligible || !MatchesView(ctx, object)) {
            continue;
        }
        for (uint32_t i = object.firstItem; i < object.firstItem + object.itemCount; ++i) {
            const auto& item = input.items[i];
            if (!item.visible || !item.Geometry().indexBuffer.IsValid()
                || ResolveGeometryRoute(item.material.capabilities, true) != GeometryRoute::GBuffer) {
                continue;
            }
            // スキニング済みの頂点を使う描画は通常の GBuffer シェーダー、頂点シェーダーで変形する描画は専用シェーダーを引く。
            AddMaterialRequest(sink, ctx, item.material, handles.gbufferShader, target);
            if (object.skinned) {
                AddMaterialRequest(sink, ctx, item.material, handles.gbufferSkinnedShader, target);
            }
            // メッシュシェーダー経路は TryPrepareMeshletDraw が元の描画命令の PSO 記述を引き継ぐ。
            if (meshlets && IsMeshletDrawCandidate(item, object.skinned, MeshletDrawPass::GBUFFER)) {
                RequestMeshletPipeline(sink, ctx.resources, MeshletDrawPass::GBUFFER, MaterialPsoDesc(ctx, item.material), target);
            }
        }
    }
}

} // namespace fbzz::renderer
