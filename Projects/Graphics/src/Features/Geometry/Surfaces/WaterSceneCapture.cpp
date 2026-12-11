/// @file    WaterSceneCapture.cpp
/// @brief   水面の屈折・水深判定用の、シーン色と深度の作業 RT へのコピー。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "WaterSceneCapture.hpp"
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
namespace fbzz::renderer {
bool WaterSceneCapture::Capture(const RenderViewInputs& ctx, const WaterDrawResources& handles)
{
    // 水面より後ろの景色 (色と深度) を、水専用のテクスチャへ複写する。水面のシェーダーが、屈折・水深・泡などを求めるために、背後の景色を読むため。
    // 水面を描く直前に呼ばれる。複写できたら真を返す。
    // 作業 RT はビューが持つ (理由は RenderViewResources::waterSceneColorRT を参照)。ビューの資源が無い入力では写せない。
    if (!ctx.viewResources) {
        return false;
    }
    RenderViewResources& view = WritePart<RenderViewResources>(ctx);
    renderer::SizedRenderTarget& sceneColorRT = view.waterSceneColorRT;
    renderer::SizedRenderTarget& sceneDepthRT = view.waterSceneDepthRT;

    // 画面と同じ大きさの色と深度のテクスチャを、無ければ作る (大きさが変わったときは作り直す)。
    (void)sceneColorRT.Ensure(ctx.resources, ctx.width, ctx.height, 1);
    (void)sceneDepthRT.Ensure(ctx.resources, ctx.width, ctx.height, renderer::CameraDepthTargetDesc(0));
    ctx.commands.SetRenderTarget(sceneColorRT, ctx.resources);
    // HDR の色を、全画面の三角形 (頂点 3 つで画面を覆う) で、水専用の色テクスチャへ写す。
    if (handles.copyColorShader.IsValid()) {
        renderer::DrawCall copyDC;
        copyDC.shader = handles.copyColorShader;
        copyDC.pipelineState = ReadPart<CommonRenderResources>(ctx).postprocPSO;
        copyDC.vertexCount = 3;
        copyDC.textures[srv::POST_COLOR] = ctx.resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
        ctx.commands.Submit(copyDC, ctx.resources);
    }
    m_color = ctx.resources.RenderTargets().GetColorTexture(sceneColorRT, 0);

    // 深度は、HDR の深度を水専用の深度テクスチャへ複写して、ピクセルシェーダーはその SRV を読む。同じ深度を、書き込み先として使いながら、読み取りも同時に行うと、競合して読み取りが解除され、背景の判定・水深・泡が壊れるため。
    // hdrRT を RTV/DSV として使いながら同じ depth を SRV(t5) で読むと DX11 の
    // read/write 競合で SRV が解除され、背景判定・水深・泡が破綻する。
    ctx.commands.SetRenderTarget(sceneDepthRT, ctx.resources);
    ctx.commands.ClearDepth();
    if (handles.depthCopyShader.IsValid()) {
        renderer::DrawCall depthDC;
        depthDC.shader = handles.depthCopyShader;
        depthDC.pipelineState = ReadPart<CommonRenderResources>(ctx).defaultPSO;
        depthDC.vertexCount = 3;
        depthDC.textures[srv::DEPTH] = ctx.resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
        ctx.commands.Submit(depthDC, ctx.resources);
    }
    m_depth = ctx.resources.RenderTargets().GetDepthTexture(sceneDepthRT);
    return true;
}
}
