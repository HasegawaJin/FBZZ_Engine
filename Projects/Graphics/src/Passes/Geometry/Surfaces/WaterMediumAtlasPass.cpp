/// @file    WaterMediumAtlasPass.cpp
/// @brief   水面の波と深度の共通データを、ビュー専用の RGBA32F アトラスへ書き込むパス (WaterMediumAtlasPass)。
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
#include <Math/LinearAlgebra/Quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
namespace fbzz::renderer {
void WaterMediumAtlasPass::Setup(PassBuilder& builder, const RenderPassContext& ctx) const
{
    if (ctx.waterMediumPlanned) {
        builder.Write(resname::WATER_MEDIUM_ATLAS)
               .WriteBlackboard(bbkey::WATER_MEDIUM_INVALIDATED)
               .WriteBlackboard(bbkey::WATER_INTERFACE_INVALIDATED);
    }
}

void WaterMediumAtlasPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.waterMediumPlanned || !ctx.handles.waterMediumAtlasRT) {
        return;
    }
    const auto& handles = GetWaterDrawResources(ctx.resources);
    WaterDrawResources::RequestSurfacePipeline(sink, ctx, handles.mediumAtlasShader, handles.mediumAtlasPSO,
        ctx.handles.waterMediumAtlasRT->Handle());
}

void WaterMediumAtlasPass::Execute(PassResources&, RenderPassContext& ctx)
{
    // Resource and Submit callbacks may replace the context publication; keep this invocation's immutable inputs alive.
    const auto sceneOwner = ctx.renderInputs;
    if (!ctx.waterMediumPlanned || !sceneOwner) {
        return;
    }
    if (ctx.handles.waterMediumBodies.empty() || !ctx.handles.waterMediumAtlasRT
        || !ctx.handles.waterMediumAtlasRT->IsValid() || !ctx.handles.waterMediumTable.IsValid()
        || !ctx.resources.Get(ctx.handles.waterMediumTable))
    {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    const auto& handles = GetWaterDrawResources(ctx.resources);
    if (!handles.mediumAtlasShader.IsValid() || !handles.mediumAtlasPSO.IsValid()) {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    ctx.renderer.SetRenderTarget(*ctx.handles.waterMediumAtlasRT, ctx.resources);
    ctx.renderer.Clear({0.0f, 0.0f, 0.0f, 0.0f});
    ctx.renderer.ClearDepth();
    const uint32_t tileResolution = ctx.handles.waterMediumTileResolution;
    if (tileResolution == 0u) {
        WaterMediumViewState(ctx).Invalidate();
        return;
    }

    for (uint32_t bodyIndex = 0; bodyIndex < ctx.handles.waterMediumBodies.size(); ++bodyIndex) {
        const auto& body = ctx.handles.waterMediumBodies[bodyIndex];
        if (body.waterInputIndex >= sceneOwner->View().water.size()) {
            WaterMediumViewState(ctx).Invalidate();
            return;
        }
        const auto& input = sceneOwner->View().water[body.waterInputIndex];
        const float spanX = body.worldBoundsXZ.z - body.worldBoundsXZ.x;
        const float spanZ = body.worldBoundsXZ.w - body.worldBoundsXZ.y;
        if (!(spanX > 1.0e-4f) || !(spanZ > 1.0e-4f)) {
            WaterMediumViewState(ctx).DisableExclusionOwner(body.waterInputIndex);
            continue;
        }

        float worldMinY = std::numeric_limits<float>::max();
        float worldMaxY = std::numeric_limits<float>::lowest();
        for (uint32_t corner = 0u; corner < 8u; ++corner) {
            const math::Vector3 local{
                (corner & 1u) != 0u ? input.aabbMax.x : input.aabbMin.x,
                (corner & 2u) != 0u ? input.aabbMax.y : input.aabbMin.y,
                (corner & 4u) != 0u ? input.aabbMax.z : input.aabbMin.z
            };
            const math::Vector4 world = input.constants.worldMatrix * math::Vector4{local.x, local.y, local.z, 1.0f};
            worldMinY = (std::min)(worldMinY, world.y);
            worldMaxY = (std::max)(worldMaxY, world.y);
        }
        if (!std::isfinite(worldMinY) || !std::isfinite(worldMaxY) || worldMaxY < worldMinY) {
            WaterMediumViewState(ctx).DisableExclusionOwner(body.waterInputIndex);
            continue;
        }
        const float verticalPadding = (std::max)(input.margin.vertical, 0.0f) + 1.0f;
        Camera atlasCamera;
        atlasCamera.m_position = {
            0.5f * (body.worldBoundsXZ.x + body.worldBoundsXZ.z),
            worldMinY - verticalPadding,
            0.5f * (body.worldBoundsXZ.y + body.worldBoundsXZ.w)
        };
        atlasCamera.m_rotation = math::Quaternion::LookRotation(
            {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f});
        atlasCamera.m_projection = ProjectionMode::Orthographic;
        atlasCamera.m_orthoHeight = spanZ;
        atlasCamera.m_aspect = spanX / spanZ;
        atlasCamera.m_near = 0.01f;
        atlasCamera.m_far = (worldMaxY - worldMinY) + verticalPadding * 2.0f + 0.1f;
        handles.UpdateCamera(ctx, &atlasCamera);
        const math::Vector4 capture{static_cast<float>(bodyIndex + 1u),
            (std::max)(input.medium.depthLimit, 0.0f), 0.0f, 0.0f};
        ctx.resources.Update(handles.mediumCaptureCB, &capture, sizeof(capture));
        ctx.renderer.SetViewport(body.tileX * tileResolution, body.tileY * tileResolution,
            tileResolution, tileResolution);

        const bool connectedOcean = input.farOceanEnabled && input.constants.horizonWaveSeams.front().w > 0.0f;
        VisitWaterPatchDraws(input, ctx, connectedOcean, true,
            [&](auto vertexBuffer, const WaterRasterIndices& indices, const WaterCB& cb, auto instanceBuffer, uint32_t instanceCount, const WaterGpuDraw&) {
                ctx.resources.Update(handles.waterCB, &cb, sizeof(cb));
                renderer::DrawCall call;
                call.vertexBuffer = vertexBuffer;
                indices.Apply(call);
                call.instanceBuffer = instanceBuffer;
                call.instanceCount = instanceCount;
                call.shader = handles.mediumAtlasShader;
                call.pipelineState = handles.mediumAtlasPSO;
                call.constantBuffers[cb::CAMERA] = handles.cameraCB;
                call.constantBuffers[cb::WATER] = handles.waterCB;
                call.constantBuffers[cb::WATER_MEDIUM_CAPTURE] = handles.mediumCaptureCB;
                call.textures[srv::WATER_FOAM] = input.foam;
                call.textures[srv::WATER_DETAIL_NOISE] = input.detailNoise;
                call.textures[srv::WATER_RIPPLE] = input.ripple.IsValid() ? input.ripple : handles.neutralRipple;
                call.textures[srv::VELOCITY_FIELD] = input.velocityField;
                ctx.renderer.Submit(call, ctx.resources);
            }, &atlasCamera, ctx.height, true, &ctx.camera);
    }
    ctx.renderer.SetViewport(0, 0, ctx.width, ctx.height);
}
}
