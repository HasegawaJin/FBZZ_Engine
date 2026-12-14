/// @file    DX12RendererDebugPreview.cpp
/// @brief   DirectX 12 の描画器の、別の描画先へ描くデバッグ用のプレビュー (IRenderGraphCommands::RenderDebugPreview)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <span>

namespace fbzz::renderer {

bool DX12Renderer::RenderDebugPreview(const DrawCall& call, ResourceHandle<RenderTargetTag> target,
                                      ResourceManager& resources)
{
    // デバッグ用に、DrawCall を別の描画先へ一時的に描く。描いた後は元の描画先・ビューポート・シザーへ戻す。
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return m_draw.RejectDraw("preview: frame closed", call, resources);
    }
    auto* previewTarget = static_cast<DX12RenderTarget*>(resources.Get(target));
    auto* previewShader = static_cast<DX12Shader*>(resources.Get(call.shader));
    auto* previewState = static_cast<DX12PipelineState*>(resources.Get(call.pipelineState));
    if (!previewTarget || !previewShader || !previewState) {
        return m_draw.RejectDraw("preview: missing target, shader or pipeline state", call, resources);
    }
    const DX12PsoCache::GraphicsPipelineInputs previewInputs{
        previewShader, previewState->GetDesc(), call.topology, previewTarget->GetColorFormat(),
        previewTarget->GetColorCount(), previewTarget->IsReversedZ(), previewTarget->HasStencil(), false};
    if (!m_pipelines.GetCache().GetOrCreate(previewInputs)) {
        return m_draw.RejectDraw("preview: pipeline state object", call, resources);
    }
    // 元の束縛状態 (描画先・ビューポート・キューブの面など) を保存しておく。
    const auto previous = m_targetState.GetRenderTargetHandle();
    const auto previousOwner = m_targetState.GetRenderTargetOwner();
    const auto previousColors = m_targetState.GetColorAttachments();
    const auto previousColorCount = m_targetState.GetColorAttachmentCount();
    const auto viewport = m_targetState.GetViewport();
    const auto scissor = m_targetState.GetScissor();
    const bool cube = m_targetState.HasCubeFace();
    const uint32_t face = m_targetState.GetCubeFace();
    const uint32_t mip = m_targetState.GetCubeMip();

    // プレビュー先へ切り替えて描く。
    m_targets.SetRenderTarget(target, resources);
    const bool submitted = m_draw.TrySubmit(call, resources);
    // キューブ RT は通常添付の RTV を持たない。プレビューを外してから面として戻す。
    auto* previousResources = ResourceLifetime::FindOwner(previousOwner);
    if (!previousResources) {
        m_targets.SetRenderTarget({}, resources);
    } else if (previousColorCount != 0) {
        if (!m_targets.SetRenderTargetColors(std::span{previousColors.data(), previousColorCount}, *previousResources)) {
            m_targets.SetRenderTarget({}, *previousResources);
        }
    } else if (cube) {
        m_targets.SetRenderTarget({}, *previousResources);
        m_targets.SetRenderTargetFace(previous, face, mip, *previousResources);
    } else {
        m_targets.SetRenderTarget(previous, *previousResources);
    }
    // 保存していたビューポートとシザー矩形を戻し、コマンドリストへ反映する。
    m_targetState.RestoreRasterRegion(viewport, scissor);
    m_targetState.ApplyRasterRegion(*m_context.GetFrameSync().GetCommandList());
    return submitted;
}

} // namespace fbzz::renderer
