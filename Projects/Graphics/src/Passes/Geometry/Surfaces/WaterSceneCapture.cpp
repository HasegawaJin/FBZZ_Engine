/// @file    WaterSceneCapture.cpp
/// @brief   水面の屈折・水深判定用の、シーン色と深度の作業 RT へのコピー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterSceneCapture.hpp"
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
namespace fbzz::renderer {
bool WaterSceneCapture::Capture(RenderPassContext& ctx, const WaterDrawResources& handles)
{
    // 作業 RT はビューが持つ (理由は WaterPassHandles::waterSceneColorRT を参照)。
    if (!ctx.handles.waterSceneColorRT || !ctx.handles.waterSceneDepthRT) {
        return false;
    }
    renderer::SizedRenderTarget& sceneColorRT = *ctx.handles.waterSceneColorRT;
    renderer::SizedRenderTarget& sceneDepthRT = *ctx.handles.waterSceneDepthRT;

    (void)sceneColorRT.Ensure(ctx.resources, ctx.width, ctx.height, 1);
    (void)sceneDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, renderer::CameraDepthTargetDesc(0));
    ctx.renderer.SetRenderTarget(sceneColorRT, ctx.resources);
    if (handles.copyColorShader.IsValid()) {
        renderer::DrawCall copyDC;
        copyDC.shader = handles.copyColorShader;
        copyDC.pipelineState = ctx.handles.postprocPSO;
        copyDC.vertexCount = 3;
        copyDC.textures[srv::POST_COLOR] = ctx.resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
        ctx.renderer.Submit(copyDC, ctx.resources);
    }
    m_color = ctx.resources.RenderTargets().GetColorTexture(sceneColorRT, 0);

    // HDR の depth を Water 専用の深度 RT へコピーし、PS ではその SRV (t5) を読む。
    // hdrRT を RTV/DSV として使いながら同じ depth を SRV(t5) で読むと DX11 の
    // read/write 競合で SRV が解除され、背景判定・水深・泡が破綻する。
    ctx.renderer.SetRenderTarget(sceneDepthRT, ctx.resources);
    ctx.renderer.ClearDepth();
    if (handles.depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = handles.depthCopyShader;
        depthDC.pipelineState = ctx.handles.defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.renderer.Submit(depthDC, ctx.resources);
    }
    m_depth = ctx.resources.RenderTargets().GetDepthTexture(sceneDepthRT);
    return true;
}
}
