/// @file    WaterInterfacePass.cpp
/// @brief   画素ごとに手前の可視水面を記録する水面境界パス (WaterInterfacePass)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterDrawResources.hpp"
#include "WaterMediumViewState.hpp"
#include "WaterPatchDraw.hpp"
#include <Graphics/Passes/Geometry/Surfaces/WaterRenderPass.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/WaterBlackboardKeys.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/View/Camera.hpp>
namespace fbzz::renderer {
void WaterInterfacePass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    if (!ctx.waterMediumPlanned || !ctx.waterInterfacePlanned) {
        return;
    }
    builder.Read(resname::HDR).Read(resname::WATER_MEDIUM_ATLAS).Write(resname::WATER_INTERFACE)
           .ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED)
           .WriteBlackboard(bbkey::WATER_INTERFACE_INVALIDATED);
}

void WaterInterfacePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.waterMediumPlanned || !ctx.waterInterfacePlanned || !ctx.handles.waterInterfaceRT) {
        return;
    }
    const auto& handles = GetWaterDrawResources(ctx.resources);
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.interfaceShader, handles.interfacePSO,
        ctx.handles.waterInterfaceRT->Handle());
}

void WaterInterfacePass::Execute(PassResources&, RenderPassContext& ctx)
{
    // A nested publication must not retire inputs still consumed by this invocation.
    const auto sceneOwner = ctx.renderInputs;
    if (!IsWaterMediumActive(ctx) || !IsWaterInterfaceActive(ctx) || !sceneOwner
        || ctx.handles.waterMediumBodies.empty() || !ctx.handles.waterInterfaceRT
        || !ctx.handles.waterInterfaceRT->IsValid()) {
        return;
    }

    const auto& handles = GetWaterDrawResources(ctx.resources);
    if (!handles.interfaceShader.IsValid() || !handles.interfacePSO.IsValid()) {
        ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
        return;
    }
    const auto& atlasTarget = ctx.Res().Target(resname::WATER_MEDIUM_ATLAS);
    const auto atlasTexture = ctx.resources.RenderTargets().GetColorTexture(atlasTarget, 0);
    const auto sceneDepth = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    if (!ctx.handles.waterMediumTable.IsValid() || !atlasTexture.IsValid() || !sceneDepth.IsValid()) {
        ctx.Res().Blackboard(bbkey::WATER_INTERFACE_INVALIDATED) = true;
        return;
    }

    ctx.renderer.SetRenderTarget(*ctx.handles.waterInterfaceRT, ctx.resources);
    ctx.renderer.SetViewport(0, 0, ctx.width, ctx.height);
    ctx.renderer.Clear({0.0f, 0.0f, 0.0f, 0.0f});
    ctx.renderer.ClearDepth();
    handles.UpdateCamera(ctx);
    for (uint32_t bodyIndex = 0; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
        const auto& body = ctx.handles.waterMediumBodies[bodyIndex];
        if (body.waterInputIndex >= sceneOwner->View().water.size()) {
            continue;
        }
        const auto& input = sceneOwner->View().water[body.waterInputIndex];
        if (input.layer >= 32 || (ctx.cullingMask & (1u << input.layer)) == 0) {
            continue;
        }

        const auto linkedRivers = WaterMediumViewState(ctx).ResolveHorizonRiverMedia(input, *sceneOwner);
        const bool connectedOcean = input.farOceanEnabled && input.constants.horizonWaveSeams.front().w > 0.0f;
        VisitWaterPatchDraws(input, ctx, connectedOcean, true,
            [&](auto vertexBuffer, const WaterRasterIndices& indices, WaterCB cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
                cb.farOceanParams.w = static_cast<float>(bodyIndex + 1u);
                cb.horizonLinkedRiverMedia = linkedRivers;
                ctx.resources.Update(handles.waterCB, &cb, sizeof(cb));
                renderer::DrawCall call;
                call.vertexBuffer = vertexBuffer;
                indices.Apply(call);
                call.instanceBuffer = instanceBuffer;
                call.instanceCount = instanceCount;
                call.shader = handles.interfaceShader;
                call.pipelineState = handles.interfacePSO;
                call.constantBuffers[cb::CAMERA] = handles.cameraCB;
                call.constantBuffers[cb::WATER] = handles.waterCB;
                call.auxiliaryPsBuffers[AuxiliaryPixelBufferIndex(srv::WATER_MEDIUM_TABLE)] = ctx.handles.waterMediumTable;
                call.textures[srv::WATER_FOAM] = input.foam;
                call.textures[srv::WATER_DETAIL_NOISE] = input.detailNoise;
                call.textures[srv::WATER_SCENE_DEPTH] = sceneDepth;
                call.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
                call.textures[srv::WATER_MEDIUM_ATLAS] = atlasTexture;
                call.textures[srv::VELOCITY_FIELD] = input.velocityField;
                ctx.renderer.Submit(call, ctx.resources);
            }, nullptr, ctx.height, true);
    }
}
}
