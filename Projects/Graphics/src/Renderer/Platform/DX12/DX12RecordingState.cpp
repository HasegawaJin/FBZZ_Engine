/// @file    DX12RecordingState.cpp
/// @brief   束縛中の描画先をハンドルから引き直し、解放済みの描画先を検出する。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12RecordingState.hpp"

#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include "Resources/DX12RenderTarget.hpp"

namespace fbzz::renderer {

DX12RenderTarget* DX12RecordingState::ResolveRenderTarget(ResourceManager* resources) const
{
    if (!m_renderTargetHandle.IsValid()) {
        return nullptr;
    }
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_renderTargetOwner);
    if (!owner || owner->GetInstanceId() != m_renderTargetOwner) {
        return nullptr;
    }
    auto* base = owner->Get(m_renderTargetHandle);
    return base ? static_cast<DX12RenderTarget*>(base) : nullptr;
}

DX12RenderTarget* DX12RecordingState::ResolveColorAttachment(uint32_t index, ResourceManager* resources) const
{
    if (index >= m_colorAttachmentCount) {
        return nullptr;
    }
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_renderTargetOwner);
    if (!owner || owner->GetInstanceId() != m_renderTargetOwner) {
        return nullptr;
    }
    const auto& attachment = m_colorAttachments[index];
    auto* base = owner->Get(attachment.target);
    auto* target = base ? static_cast<DX12RenderTarget*>(base) : nullptr;
    return target && !target->IsCubemap() && attachment.colorIndex < target->GetColorCount() ? target : nullptr;
}

bool DX12RecordingState::IsRenderTargetLost(ResourceManager* resources) const
{
    for (uint32_t index = 0; index < m_colorAttachmentCount; ++index) {
        if (!ResolveColorAttachment(index, resources)) {
            return true;
        }
    }
    return m_renderTargetHandle.IsValid() && ResolveRenderTarget(resources) == nullptr;
}

void DX12RecordingState::ReportLostRenderTarget(const char* where)
{
    if (m_reportedLostRenderTarget) {
        return;
    }
    m_reportedLostRenderTarget = true;
    FBZZ_LOG_WARN("DX12Renderer::%s: 束縛中の RT が解放済み (handle=%u:%u)。"
                  "SetRenderTarget し直すまで描画を捨てます",
                  where, m_renderTargetHandle.id, m_renderTargetHandle.gen);
}

} // namespace fbzz::renderer
