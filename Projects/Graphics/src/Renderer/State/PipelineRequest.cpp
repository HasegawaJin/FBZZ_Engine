/// @file    PipelineRequest.cpp
/// @brief   PSO 要求のハッシュと、要求の重複を除く窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/State/PipelineRequest.hpp>

#include <functional>

namespace fbzz::renderer {

size_t PipelineRequestHash::operator()(const PipelineRequest& request) const
{
    size_t hash = std::hash<uint32_t>{}(request.shader.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.shader.gen);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.pipelineState.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.pipelineState.gen);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.target.id);
    hash = hash * 1000003u ^ std::hash<uint32_t>{}(request.target.gen);
    hash = hash * 1000003u ^ static_cast<size_t>(request.topology);
    hash = hash * 1000003u ^ static_cast<size_t>(request.meshShader);
    if (request.layout) {
        const PipelineTargetLayout& layout = *request.layout;
        hash = hash * 1000003u ^ static_cast<size_t>(layout.colorCount + 1u);
        hash = hash * 1000003u ^ static_cast<size_t>(layout.reversedZ);
        hash = hash * 1000003u ^ static_cast<size_t>(layout.withStencil);
        const uint32_t used = layout.colorCount < PipelineTargetLayout::MAX_COLOR ? layout.colorCount : PipelineTargetLayout::MAX_COLOR;
        for (uint32_t index = 0; index < used; ++index) {
            hash = hash * 1000003u ^ static_cast<size_t>(layout.colorFormats[index]);
        }
    }
    return hash;
}

bool PipelineRequestSink::Add(const PipelineRequest& request)
{
    if (!request.shader.IsValid() || !request.pipelineState.IsValid()) {
        return false;
    }
    if (!m_seen.insert(request).second) {
        return false;
    }
    m_requests.push_back(request);
    return true;
}

void PipelineRequestSink::Clear()
{
    m_requests.clear();
    m_seen.clear();
}

} // namespace fbzz::renderer
