/// @file    DX12RendererTargets.cpp
/// @brief   DirectX 12 の描画器の描画先の束縛・クリア・ビューポートと、記録先コマンドリストの選択 (IRenderContext)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include "DX12Renderer.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include "Resources/DX12AccelerationStructure.hpp"
#include "Resources/DX12Buffer.hpp"
#include "Resources/DX12ConstantBuffer.hpp"
#include "Commands/DX12UploadArenaSizing.hpp"
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12PipelineTargetKey.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12Texture.hpp"
#include "Baking/DX12IblBaker.hpp"
#include "Baking/DX12HdriBaker.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include "Resources/DX12StructuredBuffer.hpp"
#include <Graphics/Renderer/Resources/BindlessIndices.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Geometry/Mesh.hpp>
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
/// @note RT → PNG エンコードは AI 連携用の共通処理。
#include "../RenderTargetCapture.hpp"
#include <cstring>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <chrono>

namespace fbzz::renderer {

namespace {
bool IsValidColorOnlyAttachment(const DX12RenderTarget* target, uint32_t colorIndex,
                                uint32_t width, uint32_t height, DXGI_FORMAT format)
{
    if (!target || target->IsCubemap() || target->HasDepth() || colorIndex >= target->GetColorCount()) {
        return false;
    }
    return target->GetWidth() == width && target->GetHeight() == height && target->GetColorFormat() == format;
}

} // namespace

void DX12Renderer::Clear(const math::Vector4& color)
{
    if (!m_context.IsFrameOpen()) {
        return;
    }
    if (IsCurrentRenderTargetLost()) {
        ReportLostRenderTarget("Clear");
        return;
    }
    const float clearColor[] = {color.x, color.y, color.z, color.w};
    if (m_currentColorAttachmentCount != 0) {
        for (uint32_t index = 0; index < m_currentColorAttachmentCount; ++index) {
            const auto* target = ResolveCurrentColorAttachment(index);
            m_context.GetCommandList()->ClearRenderTargetView(
                target->GetRtv(m_currentColorAttachments[index].colorIndex), clearColor, 0, nullptr);
        }
        return;
    }
    if (DX12RenderTarget* const target = ResolveCurrentRenderTarget()) {
        if (target->IsCubemap() && m_currentCubeRtv.ptr) {
            m_context.GetCommandList()->ClearRenderTargetView(m_currentCubeRtv, clearColor, 0, nullptr);
            m_context.GetCommandList()->ClearDepthStencilView(target->GetDsv(m_currentCubeMip),
                D3D12_CLEAR_FLAG_DEPTH, FarDepth(target->IsReversedZ()), 0, 0, nullptr);
            return;
        }
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            m_context.GetCommandList()->ClearRenderTargetView(
                target->GetRtv(index), clearColor, 0, nullptr);
        }
        // IRenderer::Clear は深度も最遠値へ戻す契約。RenderSystem は Clear(色) しか呼ばないので、
        // 残すと前の値のまま深度比較が全滅する。
        if (target->HasDepth()) {
            m_context.GetCommandList()->ClearDepthStencilView(
                target->GetDsv(), target->GetDepthClearFlags(), FarDepth(target->IsReversedZ()), 0, 0, nullptr);
        }
    } else {
        m_context.MarkBackBufferWritten();
        m_context.GetCommandList()->ClearRenderTargetView(m_context.GetCurrentRtv(), clearColor, 0, nullptr);
        // バックバッファも DX11 と同じく色クリア時に深度を 1.0 へ戻す。
        m_context.GetCommandList()->ClearDepthStencilView(
            m_context.GetDsv(), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }
}

void DX12Renderer::ClearDepth()
{
    ClearDepthRegion(0, 0, 0, 0);
}

/// @see https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-cleardepthstencilview D3D12 ClearDepthStencilView の矩形指定。
void DX12Renderer::ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (m_currentColorAttachmentCount != 0) {
        return;
    }
    if (!m_context.IsFrameOpen()) {
        return;
    }
    if (IsCurrentRenderTargetLost()) {
        ReportLostRenderTarget("ClearDepth");
        return;
    }

    // ターゲット専用の深度面を選ぶ。既定の描画先なら画面が更新されたことも記録する。
    DX12RenderTarget* const target = ResolveCurrentRenderTarget();
    if (target && !target->HasDepth()) {
        return;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depthView{};
    if (target) {
        const uint32_t depthMip = target->IsCubemap() ? m_currentCubeMip : 0;
        depthView = target->GetDsv(depthMip);
    } else {
        m_context.MarkBackBufferWritten();
        depthView = m_context.GetDsv();
    }

    // 矩形が空の指定は D3D12 へ矩形数 0 として渡し、深度面全体を遠端の値で消去する。
    const float farDepth = FarDepth(target && target->IsReversedZ());
    const D3D12_RECT region{static_cast<LONG>(x), static_cast<LONG>(y),
                            static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    const bool partial = width != 0 && height != 0;
    m_context.GetCommandList()->ClearDepthStencilView(
        depthView, target ? target->GetDepthClearFlags() : D3D12_CLEAR_FLAG_DEPTH, farDepth, 0,
        partial ? 1u : 0u, partial ? &region : nullptr);
}

DX12RenderTarget* DX12Renderer::ResolveCurrentRenderTarget(ResourceManager* resources) const
{
    if (!m_currentRenderTargetHandle.IsValid()) {
        return nullptr;
    }
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_currentRenderTargetOwner);
    if (!owner || owner->GetInstanceId() != m_currentRenderTargetOwner) {
        return nullptr;
    }
    auto* base = owner->Get(m_currentRenderTargetHandle);
    return base ? static_cast<DX12RenderTarget*>(base) : nullptr;
}

DX12RenderTarget* DX12Renderer::ResolveCurrentColorAttachment(uint32_t index, ResourceManager* resources) const
{
    if (index >= m_currentColorAttachmentCount) {
        return nullptr;
    }
    auto* owner = resources ? resources : ResourceLifetime::FindOwner(m_currentRenderTargetOwner);
    if (!owner || owner->GetInstanceId() != m_currentRenderTargetOwner) {
        return nullptr;
    }
    const auto& attachment = m_currentColorAttachments[index];
    auto* base = owner->Get(attachment.target);
    auto* target = base ? static_cast<DX12RenderTarget*>(base) : nullptr;
    return target && !target->IsCubemap() && attachment.colorIndex < target->GetColorCount() ? target : nullptr;
}

void DX12Renderer::TransitionCurrentTargetForRead()
{
    if (m_currentColorAttachmentCount != 0) {
        for (uint32_t index = 0; index < m_currentColorAttachmentCount; ++index) {
            if (auto* target = ResolveCurrentColorAttachment(index)) {
                m_stateTracker.QueueTransition(target->GetColorResource(m_currentColorAttachments[index].colorIndex),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        return;
    }
    if (auto* target = ResolveCurrentRenderTarget()) {
        if (target->IsCubemap()) {
            m_stateTracker.QueueTransition(target->GetCubeResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        else {
            for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
                m_stateTracker.QueueTransition(target->GetColorResource(index), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        if (target->HasDepth()) {
            m_stateTracker.QueueTransition(target->GetDepthResource(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
}

bool DX12Renderer::IsCurrentRenderTargetLost(ResourceManager* resources) const
{
    for (uint32_t index = 0; index < m_currentColorAttachmentCount; ++index) {
        if (!ResolveCurrentColorAttachment(index, resources)) {
            return true;
        }
    }
    return m_currentRenderTargetHandle.IsValid() && ResolveCurrentRenderTarget(resources) == nullptr;
}

void DX12Renderer::ReportLostRenderTarget(const char* where)
{
    if (m_reportedLostRenderTarget) {
        return;
    }
    m_reportedLostRenderTarget = true;
    FBZZ_LOG_WARN("DX12Renderer::%s: 束縛中の RT が解放済み (handle=%u:%u)。"
                  "SetRenderTarget し直すまで描画を捨てます",
                  where, m_currentRenderTargetHandle.id, m_currentRenderTargetHandle.gen);
}

ID3D12GraphicsCommandList* DX12Renderer::RecordingList() const
{
    if (!m_context.IsFrameOpen()) {
        return nullptr;
    }
    if (m_context.IsComputeListOpen()) {
        return m_context.GetComputeList();
    }
    return m_context.GetCommandList();
}

void DX12Renderer::RestoreGraphicsTargetState(ResourceManager&)
{
    ID3D12GraphicsCommandList* commands = m_context.GetCommandList();
    if (!commands) {
        return;
    }
    if (IsCurrentRenderTargetLost()) {
        ReportLostRenderTarget("RestoreGraphicsTargetState");
        return;
    }
    // 独立した色面を束縛していた場合は、面ごとに RTV とその資源を解決する。
    if (m_currentColorAttachmentCount != 0) {
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
        for (uint32_t index = 0; index < m_currentColorAttachmentCount; ++index) {
            const auto* target = ResolveCurrentColorAttachment(index);
            const auto colorIndex = m_currentColorAttachments[index].colorIndex;
            m_stateTracker.QueueTransition(target->GetColorResource(colorIndex), D3D12_RESOURCE_STATE_RENDER_TARGET);
            rtvs[index] = target->GetRtv(colorIndex);
        }
        m_stateTracker.FlushBarriers(commands);
        commands->OMSetRenderTargets(m_currentColorAttachmentCount, rtvs.data(), FALSE, nullptr);
        ApplyRasterRegion(*commands);
        return;
    }

    // 非同期区間へ渡す前に COMMON にした描画先を、再び書き込める状態へ戻す。
    const auto* target = ResolveCurrentRenderTarget();
    if (target) {
        QueueDrawTargetWrites(*target);
    }
    m_stateTracker.FlushBarriers(commands);
    BindDrawTargetViews(*commands, target);
    ApplyRasterRegion(*commands);
}

void DX12Renderer::QueueDrawTargetWrites(const DX12RenderTarget& target)
{
    for (uint32_t index = 0; index < target.GetColorCount(); ++index) {
        m_stateTracker.QueueTransition(target.GetColorResource(index), D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    if (target.HasDepth()) {
        m_stateTracker.QueueTransition(target.GetDepthResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
}

void DX12Renderer::BindDrawTargetViews(ID3D12GraphicsCommandList& commands, const DX12RenderTarget* target) const
{
    if (m_currentCubeRtv.ptr != 0) {
        // キャプチャ中はキューブ全体の代わりに、選択中の面と mip の RTV / DSV を戻す。
        const auto dsv = target ? target->GetDsv(m_currentCubeMip) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        commands.OMSetRenderTargets(1, &m_currentCubeRtv, FALSE, dsv.ptr ? &dsv : nullptr);
        return;
    }
    if (!target) {
        const auto rtv = m_context.GetCurrentRtv();
        const auto dsv = m_context.GetDsv();
        commands.OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        return;
    }

    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
    for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
        rtvs[index] = target->GetRtv(index);
    }
    const auto dsv = target->GetDsv();
    commands.OMSetRenderTargets(target->GetColorCount(), rtvs.data(), FALSE,
                                target->HasDepth() ? &dsv : nullptr);
}

void DX12Renderer::SetRenderTarget(ResourceHandle<RenderTargetTag> handle, ResourceManager& resources)
{
    if (!m_context.IsFrameOpen()) {
        return;
    }
    ID3D12GraphicsCommandList* commands = m_context.GetCommandList();
    // リサイズ等で旧 RT が解放されていることがあるため、読み取りへの遷移前にハンドルから引き直す。
    TransitionCurrentTargetForRead();
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));

    // 無効なハンドルはバックバッファを選ぶ。独立した色面やキューブ面の指定を解除する。
    m_currentRenderTargetHandle = target ? handle : ResourceHandle<RenderTargetTag>{};
    m_currentRenderTargetOwner = target ? resources.GetInstanceId() : 0;
    m_currentColorAttachmentCount = 0;
    m_currentCubeRtv = {};
    m_currentCubeMip = 0;
    if (target) {
        QueueDrawTargetWrites(*target);
    }

    // 旧 RT の読み取り遷移と新 RT の書き込み遷移をまとめて記録してから、描画先を束縛する。
    m_stateTracker.FlushBarriers(commands);
    BindDrawTargetViews(*commands, target);
    const auto width = target ? target->GetWidth() : m_context.GetWidth();
    const auto height = target ? target->GetHeight() : m_context.GetHeight();
    SetRasterRegion(*commands, 0, 0, width, height);
}

bool DX12Renderer::SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    const bool graphicsRecording = m_context.IsFrameOpen() && !m_context.IsComputeListOpen();
    if (!graphicsRecording) {
        return false;
    }
    if (colors.empty() || colors.size() > DX12RenderTarget::MAX_COLOR) {
        return false;
    }
    auto* commands = m_context.GetCommandList();
    if (!commands) {
        return false;
    }
    std::array<ID3D12Resource*, DX12RenderTarget::MAX_COLOR> nativeColors{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
    // 先頭の面を基準に、寸法・形式・資源の重複を状態変更前に調べる。
    const auto* firstTarget = static_cast<const DX12RenderTarget*>(resources.Get(colors.front().target));
    if (!firstTarget) {
        return false;
    }
    const uint32_t width = firstTarget->GetWidth();
    const uint32_t height = firstTarget->GetHeight();
    const auto format = firstTarget->GetColorFormat();
    for (size_t index = 0; index < colors.size(); ++index) {
        const auto& attachment = colors[index];
        const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(attachment.target));
        if (!IsValidColorOnlyAttachment(target, attachment.colorIndex, width, height, format)) {
            return false;
        }
        nativeColors[index] = target->GetColorResource(attachment.colorIndex);
        rtvs[index] = target->GetRtv(attachment.colorIndex);
        const auto previousColors = std::span{nativeColors}.first(index);
        const bool alreadyAttached = std::find(previousColors.begin(), previousColors.end(), nativeColors[index])
            != previousColors.end();
        if (!nativeColors[index] || !rtvs[index].ptr || alreadyAttached) {
            return false;
        }
    }
    // 全面を検証してから遷移と束縛を変更し、入力不正で既存の出力状態を失わない。
    TransitionCurrentTargetForRead();
    for (size_t index = 0; index < colors.size(); ++index) {
        m_stateTracker.QueueTransition(nativeColors[index], D3D12_RESOURCE_STATE_RENDER_TARGET);
    }
    m_stateTracker.FlushBarriers(commands);
    m_currentColorAttachmentCount = static_cast<uint32_t>(colors.size());
    std::copy(colors.begin(), colors.end(), m_currentColorAttachments.begin());
    m_currentRenderTargetHandle = colors.front().target;
    m_currentRenderTargetOwner = resources.GetInstanceId();
    m_currentCubeRtv = {};
    m_currentCubeMip = 0;
    commands->OMSetRenderTargets(m_currentColorAttachmentCount, rtvs.data(), FALSE, nullptr);
    SetRasterRegion(*commands, 0, 0, width, height);
    return true;
}

void DX12Renderer::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (!m_context.IsFrameOpen() || width == 0u || height == 0u) {
        return;
    }
    auto* commands = m_context.GetCommandList();
    if (!commands) {
        return;
    }

    // シャドウアトラスのタイルに絞るときは、ビューポートとシザーを一緒に更新する。
    SetRasterRegion(*commands, x, y, width, height);
}

void DX12Renderer::SetRasterRegion(ID3D12GraphicsCommandList& commands, uint32_t x, uint32_t y,
                                   uint32_t width, uint32_t height)
{
    m_currentViewport = {static_cast<float>(x), static_cast<float>(y),
                         static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    m_currentScissor = {static_cast<LONG>(x), static_cast<LONG>(y),
                        static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    ApplyRasterRegion(commands);
}

void DX12Renderer::ApplyRasterRegion(ID3D12GraphicsCommandList& commands) const
{
    commands.RSSetViewports(1, &m_currentViewport);
    commands.RSSetScissorRects(1, &m_currentScissor);
}

void DX12Renderer::SetRenderTargetFace(
    ResourceHandle<RenderTargetTag> handle, uint32_t face, uint32_t mip, ResourceManager& resources)
{
    if (!m_context.IsFrameOpen()) {
        return;
    }
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));
    if (!target || !target->IsCubemap() || face >= 6 || mip >= target->GetMipCount()) {
        return;
    }
    // 編集対象の面と mip を記憶し、同じ mip の深度面と組にして束縛する。
    TransitionCurrentTargetForRead();
    m_currentRenderTargetHandle = handle;
    m_currentRenderTargetOwner = resources.GetInstanceId();
    m_currentColorAttachmentCount = 0;
    m_currentCubeRtv = target->GetFaceRtv(face, mip);
    m_currentCubeFace = face;
    m_currentCubeMip = mip;
    m_stateTracker.QueueTransition(target->GetCubeResource(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_stateTracker.QueueTransition(target->GetDepthResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    auto* commands = m_context.GetCommandList();
    m_stateTracker.FlushBarriers(commands);
    const auto dsv = target->GetDsv(mip);
    commands->OMSetRenderTargets(1, &m_currentCubeRtv, FALSE, &dsv);

    const uint32_t mipSize = (std::max)(1u, target->GetWidth() >> mip);
    SetRasterRegion(*commands, 0, 0, mipSize, mipSize);
}

} // namespace fbzz::renderer
