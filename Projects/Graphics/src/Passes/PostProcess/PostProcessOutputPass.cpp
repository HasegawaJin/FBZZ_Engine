/// @file    PostProcessOutputPass.cpp
/// @brief   ポストプロセスチェーンの最新画像を最終出力へ描くパス (FXAA・コピー・TAA の書き出し)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/DrawCall.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

namespace {

void DrawPostProcessOutput(RenderPassContext& context, ResourceHandle<RenderTargetTag> output,
    ResourceHandle<ShaderTag> shader)
{
    const auto& handles = context.handles;
    if (!shader.IsValid() || !handles.fxaaInput.IsValid()) {
        return;
    }

    context.renderer.SetRenderTarget(output, context.resources);

    // FXAA は内部解像度からサンプル間隔を求める。手前のパスが設定した定数は使い回さない。
    const auto constants = MakeScreenPostProcCB(context.width, context.height);
    context.resources.Update(handles.postprocCB, &constants, sizeof(constants));

    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3;
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = handles.postprocPSO;
    draw.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    draw.constantBuffers[cb::POSTPROC] = handles.postprocCB;
    draw.textures[srv::POST_COLOR] = handles.fxaaInput;
    context.renderer.Submit(draw, context.resources);
}

} // namespace

void ExecuteFxaaPass(RenderPassContext& context)
{
    if (context.settings.postProcess.fxaaEnabled) {
        DrawPostProcessOutput(context, context.chainOutputRT, context.handles.fxaaShader);
    }
}

void ExecuteTAABlitPass(RenderPassContext& context)
{
    DrawPostProcessOutput(context, context.chainOutputRT, context.handles.copyColorShader);
}

void PostProcessOutputPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(m_input).Write(m_output);
}

void PostProcessOutputPass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& context) const
{
    const auto shader = m_filter == Filter::FXAA ? context.handles.fxaaShader : context.handles.copyColorShader;
    RequestFullscreenPipeline(sink, context, shader, context.resourceRegistry.Target(m_output));
}

void PostProcessOutputPass::Execute(PassResources& resources, RenderPassContext& context)
{
    const auto shader = m_filter == Filter::FXAA ? context.handles.fxaaShader : context.handles.copyColorShader;
    DrawPostProcessOutput(context, resources.Target(m_output), shader);
}

} // namespace fbzz::renderer
