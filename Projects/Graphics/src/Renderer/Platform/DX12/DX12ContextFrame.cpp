/// @file    DX12ContextFrame.cpp
/// @brief   DirectX 12 のフレーム記録の開始・提出、フェンス同期、遅延解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Context.hpp"
#include "DX12ContextSupport.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Profiler/FrameTimeline.hpp>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <vector>
#include <pix3.h>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;
using dx12_context_detail::EmitPixEvent;

namespace {

/// @note 遮蔽検知の Present-test は実 Present を行わないため、常に同期無しで投げる。
constexpr UINT kPresentSyncIntervalNoVsync = 0;

} // namespace

bool DX12Context::BeginFrame()
{
    FBZZ_PROFILE_SCOPE("DX12Frame::Begin");
    if (m_recordingPhase != RecordingPhase::IDLE || !m_swapChain || m_suspended) {
        return false;
    }
    // 通常は遮蔽中の記録を止める。バッチの画面外出力では Present-test を迂回して処理を続ける。
    if (m_occluded && !m_renderWhenOccluded) {
        // `DXGI_PRESENT_TEST` は実 Present せず可視性だけ確認する。
        if (m_swapChain->Present(kPresentSyncIntervalNoVsync, DXGI_PRESENT_TEST) != S_OK) {
            return false;
        }
        m_occluded = false;
    }
    if (m_resizePending) {
        const uint32_t width = m_pendingWidth;
        const uint32_t height = m_pendingHeight;
        m_resizePending = false;
        if (!ApplyResize(width, height)) {
            return false;
        }
    }
    FrameResource& frame = m_frames[m_frameIndex];
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::WaitForFence");
        if (!WaitForFence(frame.fenceValue)) {
            return false;
        }
    }
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::RetireResources");
        CollectDeferredReleases();
    }
    // 描画フェンスがコンピュートの完了も含むので、両方のアロケーターを再利用できる。
    if (auto* computeAllocator = m_computeAllocators[m_frameIndex].Get();
        computeAllocator && !CheckResult(computeAllocator->Reset(), "ComputeAllocator::Reset")) {
        return false;
    }
    if (!CheckResult(frame.allocator->Reset(), "CommandAllocator::Reset")
        || !CheckResult(m_commandList->Reset(frame.allocator.Get(), nullptr), "CommandList::Reset")) {
        return false;
    }
    m_frameResources[m_frameIndex].clear();
    m_bufferCopyArena.BeginFrame(m_frameIndex);
    frame.preparedSkinning.clear();
    ++m_graphicsCommandListSerial;
    m_backBufferWritten = false;
    RecordPostCopyBarriers();

    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    TransitionBackBuffer(D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv = GetCurrentRtv();
    const auto dsv = GetDsv();
    m_commandList->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    m_commandList->RSSetViewports(1, &viewport);
    m_commandList->RSSetScissorRects(1, &scissor);
    m_recordingPhase = RecordingPhase::GRAPHICS;
    m_graphicsPixEvents.Resume([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    return true;
}

uint64_t DX12Context::EndFrame()
{
    FBZZ_PROFILE_SCOPE("DX12Frame::End");
    if (!IsFrameOpen()) {
        return 0;
    }
    if (IsComputeListOpen()) {
        FBZZ_LOG_ERROR("DX12Context: コンピュートの記録を閉じる前にフレームが終了しました");
        AbortFrameRecording();
        (void)SignalFrameFence();
        return 0;
    }
    TransitionBackBuffer(D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
    m_graphicsPixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    if (!CheckResult(m_commandList->Close(), "CommandList::Close")) {
        AbortFrameRecording();
        // 未提出の描画は捨てるが、既に積んだコンピュート待機まではフェンスで回収する。
        (void)SignalFrameFence();
        return 0;
    }
    ID3D12CommandList* lists[] = {m_commandList.Get()};
    {
        const profiler::frame_timeline::Scope timelineSubmit(profiler::frame_timeline::Event::QUEUE_SUBMIT);
        m_commandQueue->ExecuteCommandLists(1, lists);
    }
    const uint64_t fenceValue = SignalFrameFence();
    if (fenceValue == 0) {
        AbortFrameRecording();
        return 0;
    }
    m_recordingPhase = RecordingPhase::IDLE;
    // 画面外出力を継続する呼び手では、表示更新のないフレームも GPU 送信とフェンス更新は完了させる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present Present submits the next image for display.
    if (m_renderWhenOccluded && !m_backBufferWritten) {
        m_frameIndex = (m_frameIndex + 1) % FRAME_COUNT;
        return fenceValue;
    }
    const UINT syncInterval = m_vsync ? 1u : 0u;
    const UINT presentFlags = (!m_vsync && m_allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    HRESULT presentResult;
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::Present");
        const profiler::frame_timeline::Scope timelinePresent(profiler::frame_timeline::Event::PRESENT, {}, syncInterval);
        presentResult = m_swapChain->Present(syncInterval, presentFlags);
    }
    if (presentResult == DXGI_STATUS_OCCLUDED) {
        // 遮蔽開始。次フレームは `BeginFrame` の Present-test 復帰待ちへ回す (エラーではない)。
        m_occluded = true;
    } else if (FAILED(presentResult)) {
        const HRESULT removedReason = m_device ? m_device->GetDeviceRemovedReason() : presentResult;
        FBZZ_LOG_ERROR("DX12Context: Present失敗 (HRESULT=0x%08X, RemovedReason=0x%08X)",
                       static_cast<unsigned int>(presentResult),
                       static_cast<unsigned int>(removedReason));
    } else {
        m_occluded = false;
    }
    m_frameIndex = (m_frameIndex + 1) % FRAME_COUNT;
    return fenceValue;
}

uint64_t DX12Context::SignalFrameFence()
{
    const uint64_t value = m_nextFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (frame)")) {
        return 0;
    }
    m_frames[m_frameIndex].fenceValue = value;
    return value;
}

void DX12Context::AbortFrameRecording()
{
    m_graphicsPixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    });
    if (IsComputeListOpen()) {
        m_computePixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
            EmitPixEvent(m_computeList.Get(), begin, color, name);
        });
    }

    // 捨てたリストの遷移が CPU 側の追跡に残るため、同じコンテキストでの記録再開を止める。
    m_recordingPhase = RecordingPhase::FAILED;
}

void DX12Context::Flush()
{
    (void)TryFlush();
}

bool DX12Context::TryFlush()
{
    if (!m_commandQueue || !m_fence) {
        return false;
    }
    // 記録中のリストは未提出。退役用に予約した値を完了扱いにすると、記録済みコマンドが使う資源を早く解放してしまう。
    if (IsFrameOpen()) {
        return WaitForSynchronousQueue();
    }

    // 同期に失敗したフレームの破棄時も、投入済みコンピュートを描画フェンスで待てるようにする。
    if (m_recordingPhase == RecordingPhase::FAILED) {
        if (!JoinSubmittedCompute()) {
            return false;
        }
        const uint64_t value = SignalFrameFence();
        return value != 0 && WaitForFence(value);
    }
    const uint64_t value = m_nextFenceValue++;
    return CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (flush)")
        && WaitForFence(value);
}

bool DX12Context::WaitForFence(uint64_t value)
{
    if (!m_fence || !m_fenceEvent) {
        return false;
    }
    // デバイス削除の通知は、フェンスが要求値に到達したという意味ではない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue ID3D12Fence::GetCompletedValue の戻り値。
    uint64_t completed = m_fence->GetCompletedValue();
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: 描画フェンスの確認中にデバイスが削除されました");
        return false;
    }
    if (completed >= value) {
        return true;
    }

    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::FENCE_WAIT, context);
    if (!CheckResult(m_fence->SetEventOnCompletion(value, m_fenceEvent), "Fence::SetEventOnCompletion")) {
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(m_fenceEvent, INFINITE);
    completed = m_fence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: 描画フェンスの完了待機に失敗しました (wait=0x%08X, completed=%llu, target=%llu)",
        static_cast<unsigned int>(waitResult), static_cast<unsigned long long>(completed),
        static_cast<unsigned long long>(value));
    return false;
}

bool DX12Context::WaitForSynchronousQueue()
{
    if (!m_commandQueue || !m_synchronousFence || !m_synchronousFenceEvent) {
        return false;
    }
    const uint64_t value = m_nextSynchronousFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_synchronousFence.Get(), value),
            "Synchronous Fence::Signal")) {
        return false;
    }
    // Signal はこのキューに提出済みのアップロードリストの後に並ぶ。記録中の描画リストはその対象外。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-signal ID3D12CommandQueue::Signal.
    uint64_t completed = m_synchronousFence->GetCompletedValue();
    if (completed != UINT64_MAX && completed >= value) {
        return true;
    }
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: 同期転送の待機中にデバイスが削除されました");
        return false;
    }
    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::SYNCHRONOUS_FENCE_WAIT, context);
    if (!CheckResult(m_synchronousFence->SetEventOnCompletion(value, m_synchronousFenceEvent),
            "Synchronous Fence::SetEventOnCompletion")) {
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(m_synchronousFenceEvent, INFINITE);
    completed = m_synchronousFence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: 同期転送の完了待機に失敗しました (wait=0x%08X)",
        static_cast<unsigned int>(waitResult));
    return false;
}

void DX12Context::RetainPreparedSkinning(std::shared_ptr<const PreparedSkinningTicket> ticket)
{
    if (IsFrameOpen() && ticket) {
        auto& owners = m_frames[m_frameIndex].preparedSkinning;
        if (owners.empty() || owners.back() != ticket) {
            owners.push_back(std::move(ticket));
        }
    }
}

void DX12Context::DeferRelease(Microsoft::WRL::ComPtr<ID3D12Resource>& resource)
{
    if (!resource) {
        return;
    }
    // フレーム記録中は次に Signal される Fence まで GPU 参照が残る。
    // フレーム外では最後に Signal 済みの Fence を待てば安全に解放できる。
    const uint64_t fenceValue = IsFrameOpen() ? m_nextFenceValue
        : (m_nextFenceValue > 0 ? m_nextFenceValue - 1 : 0);
    m_deferredResources.push_back({std::move(resource), fenceValue});
}

void DX12Context::CollectDeferredReleases()
{
    const uint64_t completed = GetCompletedFenceValue();
    const auto firstPending = std::remove_if(
        m_deferredResources.begin(), m_deferredResources.end(),
        [completed](const DeferredResource& entry) { return entry.fenceValue <= completed; });
    m_deferredResources.erase(firstPending, m_deferredResources.end());

    const uint64_t copyCompleted = m_copyFence ? m_copyFence->GetCompletedValue() : 0;
    const auto firstUploading = std::remove_if(
        m_pendingUploads.begin(), m_pendingUploads.end(),
        [completed, copyCompleted](const PendingUpload& entry) {
            const uint64_t reached = entry.onCopyQueue ? copyCompleted : completed;
            return ClassifyFenceValue(reached, entry.fenceValue) == UploadStatus::COMPLETE;
        });
    m_pendingUploads.erase(firstUploading, m_pendingUploads.end());

    // 通過済みの bindless 枠をフリーリストへ戻す。リソース本体と同じフェンスで守る。
    const auto firstLive = std::remove_if(
        m_bindlessPendingFrees.begin(), m_bindlessPendingFrees.end(),
        [this, completed](const PendingBindlessFree& entry) {
            if (entry.fenceValue > completed) {
                return false;
            }
            m_bindlessFreeList.push_back(entry.index);
            return true;
        });
    m_bindlessPendingFrees.erase(firstLive, m_bindlessPendingFrees.end());
}

} // namespace fbzz::renderer
