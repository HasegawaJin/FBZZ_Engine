/// @file    SkyPass.cpp
/// @brief   スカイドーム描画。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/Geometry/Lighting/SkyPass.hpp>
#include <Graphics/Passes/Geometry/Lighting/SunMoonPass.hpp>
#include <Graphics/Pipeline/Passes/IRenderPass.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include "Graphics/Renderer/Commands/DrawCall.hpp"
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include "../../SkyAtmosphereConstants.hpp"
#include "../GeometryPipelineRequests.hpp"

namespace fbzz::renderer {

void ExecuteSkyPass(RenderPassContext& ctx)
{
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    if (!h.skyShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid()) {
        return;
    }

    if (const auto& sky = ctx.Environment().sky) {
        PostProcCB skyPostData{};
        skyPostData.exposure = 1.0f;
        skyPostData.time     = ctx.time;
        resources.Update(h.postprocCB, &skyPostData, sizeof(PostProcCB));

        const auto atmData = MakeSkyAtmosphereConstants(&*sky);
        resources.Update(h.atmosphereCB, &atmData, sizeof(AtmosphereCB));

        renderer::DrawCall dc;
        dc.vertexBuffer       = h.skyVB;
        dc.indexBuffer        = h.skyIB;
        dc.indexCount         = h.skyIndexCount;
        dc.shader             = h.skyShader;
        dc.pipelineState      = h.skyPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        dc.constantBuffers[cb::LIGHT] = h.lightCB;
        dc.constantBuffers[cb::POSTPROC] = h.postprocCB;
        dc.constantBuffers[cb::ATMOSPHERE] = h.atmosphereCB;
        SubmitCounted(ctx, dc);
    }
}

void ExecuteSunMoonPass(RenderPassContext& ctx)
{
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;

    if (!h.sunMoonShader.IsValid() || !h.skyVB.IsValid() || !h.skyIB.IsValid()) {
        return;
    }

    const auto& environment = ctx.Environment();
    if (const auto& sunMoon = environment.sunMoon) {
        const auto skyData = MakeSkyAtmosphereConstants(environment.sky ? &*environment.sky : nullptr);
        auto atmData = skyData;
        atmData.sunIntensity          = sunMoon->sunEnabled ? sunMoon->sunDiskIntensity : 0.0f;
        atmData.moonEnabled           = sunMoon->moonEnabled ? 1.0f : 0.0f;
        atmData.moonSize              = sunMoon->moonSize;
        atmData.moonBrightness        = sunMoon->moonBrightness;
        atmData.starBrightness        = sunMoon->starBrightness;
        atmData.moonColor[0]          = sunMoon->moonColor.x;
        atmData.moonColor[1]          = sunMoon->moonColor.y;
        atmData.moonColor[2]          = sunMoon->moonColor.z;
        resources.Update(h.atmosphereCB, &atmData, sizeof(AtmosphereCB));

        renderer::DrawCall dc;
        dc.vertexBuffer       = h.skyVB;
        dc.indexBuffer        = h.skyIB;
        dc.indexCount         = h.skyIndexCount;
        dc.shader             = h.sunMoonShader;
        dc.pipelineState      = h.sunMoonPSO;
        dc.constantBuffers[cb::CAMERA] = h.frameCB;
        dc.constantBuffers[cb::LIGHT] = h.lightCB;
        dc.constantBuffers[cb::ATMOSPHERE] = h.atmosphereCB;
        SubmitCounted(ctx, dc);
        // 後段の大気フォグが同じb6を読むため、ディスクの輝度と空の散乱係数を混同させない。
        resources.Update(h.atmosphereCB, &skyData, sizeof(skyData));
    }
}


std::string_view SkyPass::Name() const { return "Sky"; }

void SkyPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    // 深度が最遠 (Reversed-Z で 0) の画素だけを埋めるので、既に描かれた不透明を読み書きする。
    builder.ReadWrite(resname::HDR);
}

void SkyPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    RequestDrawPipeline(sink, ctx.handles.skyShader, ctx.handles.skyPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void SkyPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteSkyPass(ctx);
}

std::string_view SunMoonPass::Name() const { return "SunMoon"; }

void SunMoonPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.ReadWrite(resname::HDR);
}

void SunMoonPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    RequestDrawPipeline(sink, ctx.handles.sunMoonShader, ctx.handles.sunMoonPSO, ctx.resourceRegistry.Target(resname::HDR));
}

void SunMoonPass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteSunMoonPass(ctx);
}

} // namespace fbzz::renderer
