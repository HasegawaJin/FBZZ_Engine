/// @file    DX12ContextQueues.cpp
/// @brief   DirectX 12 の描画リストの分割と、非同期コンピュートキューへの投入・合流。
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

uint64_t DX12Context::SplitGraphicsList()
{
    if (m_recordingPhase != RecordingPhase::GRAPHICS) {
        return 0;
    }
    const auto emit = [this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_commandList.Get(), begin, color, name);
    };
    // PIX の GPU スコープはリストをまたげないため、Reset 後は論理名からスコープを開き直す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-close Command-list recording boundary.
    m_graphicsPixEvents.Suspend(emit);
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (分割)")) {
        AbortFrameRecording();
        (void)SignalFrameFence();
        return 0;
    }

    ID3D12CommandList* lists[] = { m_commandList.Get() };
    m_commandQueue->ExecuteCommandLists(1, lists);
    // 次の Reset が失敗しても、投入済みの描画と先行するコンピュートの待機を回収できるようにする。
    const uint64_t value = SignalFrameFence();
    if (value == 0) {
        AbortFrameRecording();
        return 0;
    }

    // アロケーターは Reset しない。投入したリストがまだその記録メモリを読んでいる。
    if (!CheckResult(m_commandList->Reset(m_frames[m_frameIndex].allocator.Get(), nullptr),
                     "CommandList::Reset (分割)")) {
        AbortFrameRecording();
        return 0;
    }
    // Reset で全パイプライン状態が落ちた。束縛の記憶を持つ側へ知らせる。
    ++m_graphicsCommandListSerial;
    MarkPipelineStateDirty();
    m_graphicsPixEvents.Resume(emit);
    return value;
}

ID3D12GraphicsCommandList* DX12Context::BeginComputeList(uint64_t waitGraphicsFenceValue)
{
    if (!SupportsAsyncCompute() || m_recordingPhase != RecordingPhase::GRAPHICS) {
        return nullptr;
    }
    if (!CheckResult(m_computeList->Reset(m_computeAllocators[m_frameIndex].Get(), nullptr),
                     "ComputeList::Reset")) {
        return nullptr;
    }
    if (waitGraphicsFenceValue != 0 && !CheckResult(m_computeQueue->Wait(m_fence.Get(), waitGraphicsFenceValue),
            "ComputeQueue::Wait (graphics)")) {
        // 投入前なので、この区間は描画キューで記録し直せる。
        (void)CheckResult(m_computeList->Close(), "ComputeList::Close (wait failed)");
        return nullptr;
    }
    m_recordingPhase = RecordingPhase::ASYNC_COMPUTE;
    m_computePixEvents.Resume([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_computeList.Get(), begin, color, name);
    });
    return m_computeList.Get();
}

void DX12Context::EndComputeList()
{
    if (!IsComputeListOpen()) {
        return;
    }
    m_computePixEvents.Discard([this](bool begin, uint64_t color, const std::string& name) {
        EmitPixEvent(m_computeList.Get(), begin, color, name);
    });
    if (!CheckResult(m_computeList->Close(), "ComputeList::Close")) {
        AbortFrameRecording();
        (void)SignalFrameFence();
        return;
    }

    ID3D12CommandList* lists[] = { m_computeList.Get() };
    m_computeQueue->ExecuteCommandLists(1, lists);
    m_computeSubmissionPending = true;
    if (!JoinSubmittedCompute()) {
        AbortFrameRecording();
        return;
    }
    m_recordingPhase = RecordingPhase::GRAPHICS;
}

bool DX12Context::JoinSubmittedCompute()
{
    if (!m_computeSubmissionPending) {
        return true;
    }

    const uint64_t value = m_nextComputeFenceValue++;
    if (!CheckResult(m_computeQueue->Signal(m_computeFence.Get(), value), "ComputeQueue::Signal")) {
        return false;
    }
    // Signal できた値だけを待つ。以降の描画フェンスはコンピュート完了も含む。
    if (!CheckResult(m_commandQueue->Wait(m_computeFence.Get(), value), "CommandQueue::Wait (compute)")) {
        return false;
    }
    m_computeSubmissionPending = false;
    return true;
}

} // namespace fbzz::renderer
