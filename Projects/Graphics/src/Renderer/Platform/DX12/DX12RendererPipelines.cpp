/// @file    DX12RendererPipelines.cpp
/// @brief   DX12Renderer の IRenderContext の PSO 要求と、シェーダー再読み込み前の PSO の解放。解決とキャッシュは DX12PipelineResolver。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

#include <Core/Logger/Logger.hpp>

namespace fbzz::renderer {

bool DX12Renderer::PrepareShaderReload()
{
    // Flush は提出済みのコマンドだけを待つ。記録中の PSO を解放してはならない。
    if (m_context.GetFrameSync().IsFrameOpen()) {
        FBZZ_LOG_WARN("DX12Renderer: shader reload rejected while a frame is recording");
        return false;
    }
    m_context.GetFrameSync().Flush();
    m_pipelines.DiscardPipelines();
    m_recording.InvalidateRootBindings();
    return true;
}

void DX12Renderer::RequestPipeline(const PipelineRequest& request, ResourceManager& resources)
{
    m_pipelines.Request(request, resources);
}

void DX12Renderer::FlushPipelineRequests()
{
    m_pipelines.Flush();
}

uint64_t DX12Renderer::GetLatePipelineBuildCount() const
{
    return m_pipelines.GetLateBuildCount();
}

} // namespace fbzz::renderer
