/// @file    PostProcessPipelineRequests.cpp
/// @brief   全画面三角形で描くポストプロセスの PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

void RequestFullscreenPipeline(PipelineRequestSink& sink, const RenderPassContext& context,
                               ResourceHandle<ShaderTag> shader, ResourceHandle<RenderTargetTag> target)
{
    // ポストプロセスの描画は共通の PSO 記述 (postprocPSO) と既定のトポロジーで全画面三角形を描く。
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = context.handles.postprocPSO;
    request.target = target;
    sink.Add(request);
}

} // namespace fbzz::renderer
