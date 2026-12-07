/// @file    PipelineRequestSubmission.cpp
/// @brief   入口で集めた PSO の要求を、描画の前に描画スレッドへ送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Pipeline/PipelineRequestSubmission.hpp>

#include <Graphics/Renderer/IRenderer.hpp>

namespace fbzz::renderer {

void SubmitPipelineRequests(IRenderer& renderer, ResourceManager& resources, const PipelineRequestSink& sink)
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
