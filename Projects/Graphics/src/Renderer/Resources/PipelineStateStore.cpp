/// @file    PipelineStateStore.cpp
/// @brief   PipelineStateStore の実装: PSO を作って登録簿のプールへ載せる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/Resources/PipelineStateStore.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/IRenderer.hpp>
#include <Graphics/Renderer/State/IPipelineState.hpp>
#include <utility>

namespace fbzz::renderer {

PipelineStateStore::PipelineStateStore(ResourceManager& manager)
    : m_registry(manager)
{
}

ResourceHandle<PipelineStateTag> PipelineStateStore::Create(const PipelineStateDesc& desc, Where where)
{
    // PSO は状態の束で、専有メモリと呼べる実体を持たない。
    return m_registry.m_pipelineStates.Insert(m_registry.m_renderer.CreateNativePipelineState(desc), 0,
                                   "PipelineState", where.file_name(), static_cast<int>(where.line()));
}

} // namespace fbzz::renderer
