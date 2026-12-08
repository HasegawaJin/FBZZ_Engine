/// @file    PipelineRequestSubmission.cpp
/// @brief   入口で集めた PSO の要求を、描画の前に描画スレッドへ送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>

#include <Graphics/RHI/IRenderer.hpp>

namespace fbzz::renderer {

void SubmitPipelineRequests(IRenderContext& renderer, ResourceManager& resources, const PipelineRequestSink& sink)
{
    if (sink.Requests().empty()) {
        return;
    }
    for (const auto& request : sink.Requests()) {
        renderer.RequestPipeline(request, resources);
    }
    renderer.FlushPipelineRequests();
}

} // namespace fbzz::renderer
