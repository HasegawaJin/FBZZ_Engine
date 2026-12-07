/// @file    DX12FrameSync.cpp
/// @brief   DirectX 12 のキュー・フレームのフェンス同期・記録段階・遅延解放・コンピュートの投入と合流・PIX イベント。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12FrameSync.hpp"
#include "DX12CheckResult.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <string>
#include <pix3.h>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @brief PIX の論理スコープの開閉を指定のリストへ記録する関数を作る。
/// @param[in] commands 記録先のリスト。呼び出しの間だけ生きていること。
/// @note GPU 用のオーバーロードは CPU スコープも記録する。CPU イベントを別に足すとスタックで重複する。
/// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ Official CPU/GPU event pairing.
auto MakeFrameSyncPixEmitter(ID3D12GraphicsCommandList* commands)
{
    return [commands](bool begin, uint64_t color, const std::string& name) {
        if (begin) {
            PIXBeginEvent(commands, color, "%s", name.c_str());
        }
        else {
            PIXEndEvent(commands);
        }
    };
}

} // namespace

DX12FrameSync::~DX12FrameSync()
{
    Shutdown();
}

bool DX12FrameSync::Initialize(ID3D12Device* device)
{
    m_device = device;

    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!CheckResult(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)),
                     "Direct Queue の生成")) {
        return false;
    }

    for (FrameResource& frame : m_frames) {
        if (!CheckResult(m_device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)), "CommandAllocator の生成")) {
            return false;
        }
    }
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            m_frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&m_commandList)), "CommandList の生成")) {
        return false;
    }
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (初期化)")) {
        return false;
    }
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "Fence の生成")) {
        return false;
    }
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_fenceEvent == nullptr) {
        return false;
    }
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
            IID_PPV_ARGS(&m_synchronousFence)), "Synchronous Fence の生成")) {
        return false;
    }
    m_synchronousFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_synchronousFenceEvent == nullptr) {
        return false;
    }
    m_nextSynchronousFenceValue = 1;

    CreateComputeQueue();
    return true;
}

void DX12FrameSync::CreateComputeQueue()
{
    // 画面空間 Compute をジオメトリ描画と重ねるためのキュー。使うかどうかを決めるのは
    // RenderSettings::asyncCompute (既定 false) で、ここは «機械が持っているか» だけを見る。
    // `FBZZ_ASYNC_COMPUTE=0` は機械側の強制停止 (検証レイヤーでの切り分け用)。
    /// @see Docs/design/async-compute.md
    D3D12_COMMAND_QUEUE_DESC computeDesc{};
    computeDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    bool computeReady = SUCCEEDED(m_device->CreateCommandQueue(&computeDesc, IID_PPV_ARGS(&m_computeQueue)))
                     && SUCCEEDED(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_computeFence)));
    if (computeReady) {
        for (auto& allocator : m_computeAllocators) {
            if (FAILED(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                                        IID_PPV_ARGS(&allocator)))) {
                computeReady = false;
                break;
            }
        }
    }
    if (computeReady) {
        computeReady = SUCCEEDED(m_device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_COMPUTE, m_computeAllocators[0].Get(), nullptr,
            IID_PPV_ARGS(&m_computeList)));
    }
    if (computeReady) {
        computeReady = CheckResult(m_computeList->Close(), "ComputeList::Close (初期化)");
    }
    if (computeReady) {
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_ASYNC_COMPUTE", value, 8) > 0 && value[0] == L'0') {
            m_useAsyncCompute = false;
        }
        FBZZ_LOG_INFO("DX12Context: コンピュートキュー %s",
                      m_useAsyncCompute ? "利用可" : "無効 (FBZZ_ASYNC_COMPUTE=0)");
    } else {
        m_computeQueue.Reset();
        m_computeFence.Reset();
        m_computeList.Reset();
        for (auto& allocator : m_computeAllocators) {
            allocator.Reset();
        }
        FBZZ_LOG_WARN("DX12Context: コンピュートキューを作れません。Compute は描画キューで行います");
    }
}

void DX12FrameSync::DiscardPixEvents()
{
    m_computePixEvents.Discard(MakeFrameSyncPixEmitter(m_computeList.Get()));
    m_graphicsPixEvents.Discard(MakeFrameSyncPixEmitter(m_commandList.Get()));
}

void DX12FrameSync::Shutdown()
{
    if (m_fenceEvent) {
        CloseHandle(m_fenceEvent);
        m_fenceEvent = nullptr;
    }
    if (m_synchronousFenceEvent) {
        CloseHandle(m_synchronousFenceEvent);
        m_synchronousFenceEvent = nullptr;
    }
    m_recordingPhase = RecordingPhase::IDLE;
    m_computeSubmissionPending = false;

    // 呼び出し側が Flush 済みなので、キューとリストはこの順に手放してよい (コンピュート → 描画)。
    m_computeList.Reset();
    for (auto& allocator : m_computeAllocators) {
        allocator.Reset();
    }
    m_computeFence.Reset();
    m_computeQueue.Reset();
    m_fence.Reset();
    m_synchronousFence.Reset();
    m_commandList.Reset();
    for (auto& frame : m_frames) {
        frame.preparedSkinning.clear();
        frame.allocator.Reset();
        frame.fenceValue = 0;
    }
    m_deferredResources.clear();
    m_commandQueue.Reset();
    m_device = nullptr;
}

bool DX12FrameSync::WaitForFrameSlot()
{
    FBZZ_PROFILE_SCOPE("DX12Frame::WaitForFence");
    return WaitForFence(m_frames[m_frameIndex].fenceValue);
}

bool DX12FrameSync::BeginRecording()
{
    FrameResource& frame = m_frames[m_frameIndex];
    // 描画フェンスがコンピュートの完了も含むので、両方のアロケーターを再利用できる。
    if (auto* computeAllocator = m_computeAllocators[m_frameIndex].Get();
        computeAllocator && !CheckResult(computeAllocator->Reset(), "ComputeAllocator::Reset")) {
        return false;
    }
    if (!CheckResult(frame.allocator->Reset(), "CommandAllocator::Reset")
        || !CheckResult(m_commandList->Reset(frame.allocator.Get(), nullptr), "CommandList::Reset")) {
        return false;
    }
    frame.preparedSkinning.clear();
    ++m_graphicsCommandListSerial;
    m_backBufferWritten = false;
    return true;
}

void DX12FrameSync::EnterGraphicsPhase()
{
    m_recordingPhase = RecordingPhase::GRAPHICS;
    m_graphicsPixEvents.Resume(MakeFrameSyncPixEmitter(m_commandList.Get()));
}

uint64_t DX12FrameSync::SubmitFrame()
{
    m_graphicsPixEvents.Discard(MakeFrameSyncPixEmitter(m_commandList.Get()));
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
    return fenceValue;
}

void DX12FrameSync::AbortUnfinishedCompute()
{
    FBZZ_LOG_ERROR("DX12Context: コンピュートの記録を閉じる前にフレームが終了しました");
    AbortFrameRecording();
    (void)SignalFrameFence();
}

uint64_t DX12FrameSync::SignalFrameFence()
{
    const uint64_t value = m_nextFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (frame)")) {
        return 0;
    }
    m_frames[m_frameIndex].fenceValue = value;
    return value;
}

void DX12FrameSync::AbortFrameRecording()
{
    m_graphicsPixEvents.Discard(MakeFrameSyncPixEmitter(m_commandList.Get()));
    if (IsComputeListOpen()) {
        m_computePixEvents.Discard(MakeFrameSyncPixEmitter(m_computeList.Get()));
    }

    // 捨てたリストの遷移が CPU 側の追跡に残るため、同じコンテキストでの記録再開を止める。
    m_recordingPhase = RecordingPhase::FAILED;
}

void DX12FrameSync::Flush()
{
    (void)TryFlush();
}

bool DX12FrameSync::TryFlush()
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

bool DX12FrameSync::SignalNextFence(uint64_t& outValue, const char* operation)
{
    outValue = m_nextFenceValue++;
    return CheckResult(m_commandQueue->Signal(m_fence.Get(), outValue), operation);
}

bool DX12FrameSync::WaitForFence(uint64_t value)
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

bool DX12FrameSync::WaitForSynchronousQueue()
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

void DX12FrameSync::RetainPreparedSkinning(std::shared_ptr<const PreparedSkinningTicket> ticket)
{
    if (IsFrameOpen() && ticket) {
        auto& owners = m_frames[m_frameIndex].preparedSkinning;
        if (owners.empty() || owners.back() != ticket) {
            owners.push_back(std::move(ticket));
        }
    }
}

void DX12FrameSync::DeferRelease(Microsoft::WRL::ComPtr<ID3D12Resource>& resource)
{
    if (!resource) {
        return;
    }
    // フレーム記録中は次に Signal される Fence まで GPU 参照が残る。
    // フレーム外では最後に Signal 済みの Fence を待てば安全に解放できる。
    m_deferredResources.push_back({std::move(resource), GetRetirementFenceValue()});
}

void DX12FrameSync::CollectDeferredReleases()
{
    const uint64_t completed = GetCompletedFenceValue();
    const auto firstPending = std::remove_if(
        m_deferredResources.begin(), m_deferredResources.end(),
        [completed](const DeferredResource& entry) { return entry.fenceValue <= completed; });
    m_deferredResources.erase(firstPending, m_deferredResources.end());
}

uint64_t DX12FrameSync::SplitGraphicsList()
{
    if (m_recordingPhase != RecordingPhase::GRAPHICS) {
        return 0;
    }
    const auto emit = MakeFrameSyncPixEmitter(m_commandList.Get());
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

ID3D12GraphicsCommandList* DX12FrameSync::BeginComputeList(uint64_t waitGraphicsFenceValue)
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
    m_computePixEvents.Resume(MakeFrameSyncPixEmitter(m_computeList.Get()));
    return m_computeList.Get();
}

void DX12FrameSync::EndComputeList()
{
    if (!IsComputeListOpen()) {
        return;
    }
    m_computePixEvents.Discard(MakeFrameSyncPixEmitter(m_computeList.Get()));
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

bool DX12FrameSync::JoinSubmittedCompute()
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

uint64_t DX12FrameSync::BeginPixEvent(ID3D12GraphicsCommandList* commands,
                                      std::string_view name, uint64_t color)
{
    if (!commands) {
        return 0;
    }
    const auto emit = MakeFrameSyncPixEmitter(commands);
    if (commands == m_computeList.Get() && IsComputeListOpen()) {
        return m_computePixEvents.Begin(name, color, emit);
    }
    if (commands == m_commandList.Get() && IsFrameOpen()) {
        return m_graphicsPixEvents.Begin(name, color, emit);
    }
    return 0;
}

void DX12FrameSync::EndPixEvent(ID3D12GraphicsCommandList* commands, uint64_t token)
{
    if (!commands || token == 0) {
        return;
    }
    const auto emit = MakeFrameSyncPixEmitter(commands);
    if (commands == m_computeList.Get()) {
        m_computePixEvents.End(token, emit);
    }
    else if (commands == m_commandList.Get()) {
        m_graphicsPixEvents.End(token, emit);
    }
}

} // namespace fbzz::renderer
