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
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    if (m_recording.IsRenderTargetLost()) {
        m_recording.ReportLostRenderTarget("Clear");
        return;
    }
    const float clearColor[] = {color.x, color.y, color.z, color.w};
    if (m_recording.GetColorAttachmentCount() != 0) {
        for (uint32_t index = 0; index < m_recording.GetColorAttachmentCount(); ++index) {
            const auto* target = m_recording.ResolveColorAttachment(index);
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(
                target->GetRtv(m_recording.GetColorAttachments()[index].colorIndex), clearColor, 0, nullptr);
        }
        return;
    }
    if (DX12RenderTarget* const target = m_recording.ResolveRenderTarget()) {
        if (target->IsCubemap() && m_recording.GetCubeRtv().ptr) {
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(m_recording.GetCubeRtv(), clearColor, 0, nullptr);
            m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(target->GetDsv(m_recording.GetCubeMip()),
                D3D12_CLEAR_FLAG_DEPTH, FarDepth(target->IsReversedZ()), 0, 0, nullptr);
            return;
        }
        for (uint32_t index = 0; index < target->GetColorCount(); ++index) {
            m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(
                target->GetRtv(index), clearColor, 0, nullptr);
        }
        // IRenderer::Clear は深度も最遠値へ戻す契約。RenderSystem は Clear(色) しか呼ばないので、
        // 残すと前の値のまま深度比較が全滅する。
        if (target->HasDepth()) {
            m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
                target->GetDsv(), target->GetDepthClearFlags(), FarDepth(target->IsReversedZ()), 0, 0, nullptr);
        }
    } else {
        m_context.GetFrameSync().MarkBackBufferWritten();
        m_context.GetFrameSync().GetCommandList()->ClearRenderTargetView(m_context.GetSwapChain().GetCurrentRtv(), clearColor, 0, nullptr);
        // バックバッファも DX11 と同じく色クリア時に深度を 1.0 へ戻す。
        m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
            m_context.GetSwapChain().GetDsv(), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }
}

void DX12Renderer::ClearDepth()
{
    ClearDepthRegion(0, 0, 0, 0);
}

/// @see https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-cleardepthstencilview D3D12 ClearDepthStencilView の矩形指定。
void DX12Renderer::ClearDepthRegion(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (m_recording.GetColorAttachmentCount() != 0) {
        return;
    }
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    if (m_recording.IsRenderTargetLost()) {
        m_recording.ReportLostRenderTarget("ClearDepth");
        return;
    }

    // ターゲット専用の深度面を選ぶ。既定の描画先なら画面が更新されたことも記録する。
    DX12RenderTarget* const target = m_recording.ResolveRenderTarget();
    if (target && !target->HasDepth()) {
        return;
    }
    D3D12_CPU_DESCRIPTOR_HANDLE depthView{};
    if (target) {
        const uint32_t depthMip = target->IsCubemap() ? m_recording.GetCubeMip() : 0;
        depthView = target->GetDsv(depthMip);
    } else {
        m_context.GetFrameSync().MarkBackBufferWritten();
        depthView = m_context.GetSwapChain().GetDsv();
    }

    // 矩形が空の指定は D3D12 へ矩形数 0 として渡し、深度面全体を遠端の値で消去する。
    const float farDepth = FarDepth(target && target->IsReversedZ());
    const D3D12_RECT region{static_cast<LONG>(x), static_cast<LONG>(y),
                            static_cast<LONG>(x + width), static_cast<LONG>(y + height)};
    const bool partial = width != 0 && height != 0;
    m_context.GetFrameSync().GetCommandList()->ClearDepthStencilView(
        depthView, target ? target->GetDepthClearFlags() : D3D12_CLEAR_FLAG_DEPTH, farDepth, 0,
        partial ? 1u : 0u, partial ? &region : nullptr);
}

void DX12Renderer::TransitionCurrentTargetForRead()
{
    if (m_recording.GetColorAttachmentCount() != 0) {
        for (uint32_t index = 0; index < m_recording.GetColorAttachmentCount(); ++index) {
            if (auto* target = m_recording.ResolveColorAttachment(index)) {
                m_stateTracker.QueueTransition(target->GetColorResource(m_recording.GetColorAttachments()[index].colorIndex),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        return;
    }
    if (auto* target = m_recording.ResolveRenderTarget()) {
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

ID3D12GraphicsCommandList* DX12Renderer::RecordingList() const
{
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return nullptr;
    }
    if (m_context.GetFrameSync().IsComputeListOpen()) {
        return m_context.GetFrameSync().GetComputeList();
    }
    return m_context.GetFrameSync().GetCommandList();
}

void DX12Renderer::RestoreGraphicsTargetState(ResourceManager&)
{
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        return;
    }
    if (m_recording.IsRenderTargetLost()) {
        m_recording.ReportLostRenderTarget("RestoreGraphicsTargetState");
        return;
    }
    // 独立した色面を束縛していた場合は、面ごとに RTV とその資源を解決する。
    if (m_recording.GetColorAttachmentCount() != 0) {
        std::array<D3D12_CPU_DESCRIPTOR_HANDLE, DX12RenderTarget::MAX_COLOR> rtvs{};
        for (uint32_t index = 0; index < m_recording.GetColorAttachmentCount(); ++index) {
            const auto* target = m_recording.ResolveColorAttachment(index);
            const auto colorIndex = m_recording.GetColorAttachments()[index].colorIndex;
            m_stateTracker.QueueTransition(target->GetColorResource(colorIndex), D3D12_RESOURCE_STATE_RENDER_TARGET);
            rtvs[index] = target->GetRtv(colorIndex);
        }
        m_stateTracker.FlushBarriers(commands);
        commands->OMSetRenderTargets(m_recording.GetColorAttachmentCount(), rtvs.data(), FALSE, nullptr);
        m_recording.ApplyRasterRegion(*commands);
        return;
    }

    // 非同期区間へ渡す前に COMMON にした描画先を、再び書き込める状態へ戻す。
    const auto* target = m_recording.ResolveRenderTarget();
    if (target) {
        QueueDrawTargetWrites(*target);
    }
    m_stateTracker.FlushBarriers(commands);
    BindDrawTargetViews(*commands, target);
    m_recording.ApplyRasterRegion(*commands);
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
    if (m_recording.HasCubeFace()) {
        // キャプチャ中はキューブ全体の代わりに、選択中の面と mip の RTV / DSV を戻す。
        const auto cubeRtv = m_recording.GetCubeRtv();
        const auto dsv = target ? target->GetDsv(m_recording.GetCubeMip()) : D3D12_CPU_DESCRIPTOR_HANDLE{};
        commands.OMSetRenderTargets(1, &cubeRtv, FALSE, dsv.ptr ? &dsv : nullptr);
        return;
    }
    if (!target) {
        const auto rtv = m_context.GetSwapChain().GetCurrentRtv();
        const auto dsv = m_context.GetSwapChain().GetDsv();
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
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    ID3D12GraphicsCommandList* commands = m_context.GetFrameSync().GetCommandList();
    // リサイズ等で旧 RT が解放されていることがあるため、読み取りへの遷移前にハンドルから引き直す。
    TransitionCurrentTargetForRead();
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));

    // 無効なハンドルはバックバッファを選ぶ。独立した色面やキューブ面の指定を解除する。
    m_recording.SelectRenderTarget(target ? handle : ResourceHandle<RenderTargetTag>{},
                                   target ? resources.GetInstanceId() : 0);
    if (target) {
        QueueDrawTargetWrites(*target);
    }

    // 旧 RT の読み取り遷移と新 RT の書き込み遷移をまとめて記録してから、描画先を束縛する。
    m_stateTracker.FlushBarriers(commands);
    BindDrawTargetViews(*commands, target);
    const auto width = target ? target->GetWidth() : m_context.GetSwapChain().GetWidth();
    const auto height = target ? target->GetHeight() : m_context.GetSwapChain().GetHeight();
    SetRasterRegion(*commands, 0, 0, width, height);
}

bool DX12Renderer::SetRenderTargetColors(std::span<const RenderTargetColorAttachment> colors, ResourceManager& resources)
{
    const bool graphicsRecording = m_context.GetFrameSync().IsFrameOpen() && !m_context.GetFrameSync().IsComputeListOpen();
    if (!graphicsRecording) {
        return false;
    }
    if (colors.empty() || colors.size() > DX12RenderTarget::MAX_COLOR) {
        return false;
    }
    auto* commands = m_context.GetFrameSync().GetCommandList();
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
    m_recording.SelectColorAttachments(colors, resources.GetInstanceId());
    commands->OMSetRenderTargets(m_recording.GetColorAttachmentCount(), rtvs.data(), FALSE, nullptr);
    SetRasterRegion(*commands, 0, 0, width, height);
    return true;
}

void DX12Renderer::SetViewport(uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    if (!m_context.GetFrameSync().IsFrameOpen() || width == 0u || height == 0u) {
        return;
    }
    auto* commands = m_context.GetFrameSync().GetCommandList();
    if (!commands) {
        return;
    }

    // シャドウアトラスのタイルに絞るときは、ビューポートとシザーを一緒に更新する。
    SetRasterRegion(*commands, x, y, width, height);
}

void DX12Renderer::SetRasterRegion(ID3D12GraphicsCommandList& commands, uint32_t x, uint32_t y,
                                   uint32_t width, uint32_t height)
{
    m_recording.SetRasterRegion(x, y, width, height);
    m_recording.ApplyRasterRegion(commands);
}

void DX12Renderer::SetRenderTargetFace(
    ResourceHandle<RenderTargetTag> handle, uint32_t face, uint32_t mip, ResourceManager& resources)
{
    if (!m_context.GetFrameSync().IsFrameOpen()) {
        return;
    }
    const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(handle));
    if (!target || !target->IsCubemap() || face >= 6 || mip >= target->GetMipCount()) {
        return;
    }
    // 編集対象の面と mip を記憶し、同じ mip の深度面と組にして束縛する。
    TransitionCurrentTargetForRead();
    m_recording.SelectCubeFace(handle, resources.GetInstanceId(), target->GetFaceRtv(face, mip), face, mip);
    m_stateTracker.QueueTransition(target->GetCubeResource(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_stateTracker.QueueTransition(target->GetDepthResource(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
    auto* commands = m_context.GetFrameSync().GetCommandList();
    m_stateTracker.FlushBarriers(commands);
    const auto dsv = target->GetDsv(mip);
    const auto cubeRtv = m_recording.GetCubeRtv();
    commands->OMSetRenderTargets(1, &cubeRtv, FALSE, &dsv);

    const uint32_t mipSize = (std::max)(1u, target->GetWidth() >> mip);
    SetRasterRegion(*commands, 0, 0, mipSize, mipSize);
}

} // namespace fbzz::renderer
