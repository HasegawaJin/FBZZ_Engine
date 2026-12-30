/// @file    DX12FrameSync.cpp
/// @brief   DirectX 12 のキュー・フレームのフェンス同期・記録段階・遅延解放・コンピュートの投入と合流・PIX イベント。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12FrameSync.hpp"
#include "DX12CheckResult.hpp"
#include "DX12ObjectNaming.hpp"
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <algorithm>
#include <string>
#include <pix3.h>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @brief 論理スコープの開閉を、PIX のイベントと GPU の目印の両方で指定のリストへ記録する関数を作る。
/// @param[in] commands 記録先のリスト。呼び出しの間だけ生きていること。
/// @param[in,out] markers 同じリストの目印。GPU が落ちた後に、止まったスコープの名前を調べるのに使う。
/// @note GPU 用のオーバーロードは CPU スコープも記録する。CPU イベントを別に足すとスタックで重複する。
/// @see https://devblogs.microsoft.com/pix/winpixeventruntime/ Official CPU/GPU event pairing.
auto MakeScopeEmitter(ID3D12GraphicsCommandList* commands, DX12PassMarkers& markers)
{
    // PIX (Microsoft の GPU デバッグ・解析ツール) は、コマンドリストに「ここから○○の区間」という印 (イベント) を入れると、
    // キャプチャ画面で GPU の処理を名前付きで見られる。その印を記録する小さな関数 (ラムダ) を返す。begin なら開始、そうでなければ終了。
    return [commands, &markers](bool begin, uint64_t color, const std::string& name) {
        if (begin) {
            PIXBeginEvent(commands, color, "%s", name.c_str());
            markers.Begin(name);
        }
        else {
            markers.End();
            PIXEndEvent(commands);
        }
    };
}

} // namespace

DX12FrameSync::~DX12FrameSync()
{
    // 破棄時に GPU 資源とイベントを解放する。
    Shutdown();
}

bool DX12FrameSync::Initialize(ID3D12Device* device)
{
    // フレームの同期に必要な GPU 資源を作る。
    // ・描画キュー (GPU へ命令を送る窓口) ・フレームごとのコマンドアロケーター (命令を溜めるメモリ)
    // ・コマンドリスト (命令の帳面) ・フェンス (GPU の進み具合を知るための番号) と、待機に使う Windows のイベント。
    m_device = device;

    // DIRECT は、描画・コンピュート・コピーのすべてを実行できる万能のキュー種別。
    D3D12_COMMAND_QUEUE_DESC queueDesc{};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!CheckResult(m_device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_commandQueue)),
                     "Create direct queue")) {
        return false;
    }
    SetObjectName(m_commandQueue.Get(), "Graphics Queue");

    // フレームスロットごとにコマンドアロケーターを作る。
    // アロケーターは、GPU がそのフレームを実行し終えるまで Reset できないので、スロットごとに分けて持つ。
    for (FrameResource& frame : m_frames) {
        if (!CheckResult(m_device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)), "Create command allocator")) {
            return false;
        }
        SetIndexedObjectName(frame.allocator.Get(), "Frame Allocator", static_cast<uint32_t>(&frame - m_frames.data()));
    }
    // コマンドリストを作る。リストは 1 つを使い回し、毎フレーム Reset して記録し直す。
    // 作った直後は記録中の状態なので、いったん Close して「記録していない」状態にそろえる。
    if (!CheckResult(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
            m_frames[0].allocator.Get(), nullptr, IID_PPV_ARGS(&m_commandList)), "Create command list")) {
        return false;
    }
    SetObjectName(m_commandList.Get(), "Frame Graphics List");
    m_graphicsMarkers.Initialize(m_device, m_commandList.Get(), "Graphics Queue");
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (init)")) {
        return false;
    }
    // フェンスを作る。GPU が処理を終えるたびに、この番号が増えていく。CPU は番号を見て完了を知る。
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "Create fence")) {
        return false;
    }
    SetObjectName(m_fence.Get(), "Frame Fence");
    // フェンスが指定の値に達したら立つ Windows のイベントを作る。CPU がスレッドを眠らせて GPU の完了を待つのに使う。
    m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_fenceEvent == nullptr) {
        return false;
    }
    // 同期転送 (CPU が結果をその場で待つ転送) 専用のフェンスを別に持つ。描画フェンスの番号と混ざらないようにするため。
    if (!CheckResult(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
            IID_PPV_ARGS(&m_synchronousFence)), "Create synchronous fence")) {
        return false;
    }
    SetObjectName(m_synchronousFence.Get(), "Synchronous Upload Fence");
    m_synchronousFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (m_synchronousFenceEvent == nullptr) {
        return false;
    }
    m_nextSynchronousFenceValue = 1;

    // 描画と並行して動かせる非同期コンピュート用のキューを作る (作れなくても起動は続ける)。
    CreateComputeQueue();
    return true;
}

void DX12FrameSync::CreateComputeQueue()
{
    // 非同期コンピュート用のキュー・フェンス・アロケーター・リストを作る。
    // GPU は描画キューとは別のコンピュートキューを同時に動かせる。画面空間の計算処理をジオメトリ描画と重ねて、GPU の空き時間を減らすのが目的。
    // どれか 1 つでも作れなければ全部を捨て、計算も描画キューで行う。
    // 画面空間 Compute をジオメトリ描画と重ねるためのキュー。使うかどうかを決めるのは
    // RenderSettings::asyncCompute (既定 false) で、ここは «機械が持っているか» だけを見る。
    // `FBZZ_ASYNC_COMPUTE=0` は機械側の強制停止 (検証レイヤーでの切り分け用)。
    /// @see Docs/design/async-compute.md
    // COMPUTE 種別のキューは、描画はできないが計算 (ディスパッチ) とコピーを実行できる。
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
        computeReady = CheckResult(m_computeList->Close(), "ComputeList::Close (init)");
    }
    if (computeReady) {
        SetObjectName(m_computeQueue.Get(), "Async Compute Queue");
        SetObjectName(m_computeFence.Get(), "Async Compute Fence");
        SetObjectName(m_computeList.Get(), "Frame Compute List");
        m_computeMarkers.Initialize(m_device, m_computeList.Get(), "Async Compute Queue");
        for (uint32_t index = 0; index < m_computeAllocators.size(); ++index) {
            SetIndexedObjectName(m_computeAllocators[index].Get(), "Compute Allocator", index);
        }

        // 環境変数で非同期コンピュートを強制的に止められるようにする。検証レイヤーなどで問題の切り分けをするため。
        wchar_t value[8]{};
        if (GetEnvironmentVariableW(L"FBZZ_ASYNC_COMPUTE", value, 8) > 0 && value[0] == L'0') {
            m_useAsyncCompute = false;
        }
        FBZZ_LOG_INFO("DX12Context: compute queue %s",
                      m_useAsyncCompute ? "available" : "disabled (FBZZ_ASYNC_COMPUTE=0)");
    } else {
        // 作れなかったので、半端に作ったものを全部手放す。
        m_computeQueue.Reset();
        m_computeFence.Reset();
        m_computeList.Reset();
        for (auto& allocator : m_computeAllocators) {
            allocator.Reset();
        }
        FBZZ_LOG_WARN("DX12Context: cannot create the compute queue. Compute runs on the graphics queue");
    }
}

void DX12FrameSync::DiscardPixEvents()
{
    // 記録中のコマンドリストに開いたままの PIX イベントを、閉じずに捨てる (論理スコープの記録だけを破棄する)。
    m_computePixEvents.Discard(MakeScopeEmitter(m_computeList.Get(), m_computeMarkers));
    m_graphicsPixEvents.Discard(MakeScopeEmitter(m_commandList.Get(), m_graphicsMarkers));
}

void DX12FrameSync::Shutdown()
{
    // 終了処理。Windows のイベントを閉じ、コンピュート側 → 描画側の順に GPU 資源を手放す。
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

    // 目印はリストを参照しているので、先に手放す。GPU は書き込みを終えている。
    m_computeMarkers.Shutdown();
    m_graphicsMarkers.Shutdown();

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
        frame.allocator.Reset();
        frame.fenceValue = 0;
    }
    m_deferredResources.clear();
    m_commandQueue.Reset();
    m_device = nullptr;
}

bool DX12FrameSync::WaitForFrameSlot()
{
    // 今のフレームスロットを前回使った GPU の作業が終わるまで待つ。
    // フレームを 2 つ重ねて先行させる (FRAME_COUNT) ため、2 フレーム前の作業が終わっていればすぐ戻る。
    FBZZ_PROFILE_SCOPE("DX12Frame::WaitForFence");
    return WaitForFence(m_frames[m_frameIndex].fenceValue);
}

bool DX12FrameSync::BeginRecording()
{
    // 今のフレームのコマンドアロケーターとコマンドリストをリセットして、命令を記録できる状態にする。
    // アロケーターの Reset は、GPU がそのメモリを使い終わった後でなければ行えない (WaitForFrameSlot の後)。
    FrameResource& frame = m_frames[m_frameIndex];
    // 描画フェンスがコンピュートの完了も含むので、両方のアロケーターを再利用できる。
    if (auto* computeAllocator = m_computeAllocators[m_frameIndex].Get();
        computeAllocator && !CheckResult(computeAllocator->Reset(), "ComputeAllocator::Reset", m_device)) {
        return false;
    }
    if (!CheckResult(frame.allocator->Reset(), "CommandAllocator::Reset", m_device)
        || !CheckResult(m_commandList->Reset(frame.allocator.Get(), nullptr), "CommandList::Reset", m_device)) {
        return false;
    }
    ++m_graphicsCommandListSerial;
    m_backBufferWritten = false;
    return true;
}

void DX12FrameSync::EnterGraphicsPhase()
{
    // 記録の段階を「描画」にし、PIX の描画イベントを開き直す。
    m_recordingPhase = RecordingPhase::GRAPHICS;
    m_graphicsPixEvents.Resume(MakeScopeEmitter(m_commandList.Get(), m_graphicsMarkers));
}

uint64_t DX12FrameSync::SubmitFrame()
{
    // 記録したコマンドリストを Close して GPU のキューへ提出し、完了を知らせるフェンスの値を予約する。
    // 失敗したときは記録を放棄して 0 を返す。
    m_graphicsPixEvents.Discard(MakeScopeEmitter(m_commandList.Get(), m_graphicsMarkers));
    if (!CheckResult(m_commandList->Close(), "CommandList::Close", m_device)) {
        AbortFrameRecording();
        // 未提出の描画は捨てるが、提出済みのコンピュートまではフェンスで回収する。
        (void)JoinSubmittedCompute();
        (void)SignalFrameFence();
        return 0;
    }
    // ExecuteCommandLists は「このコマンドリストを GPU で実行して」という依頼。実行は GPU 側で非同期に進む。
    ID3D12CommandList* lists[] = {m_commandList.Get()};
    {
        const profiler::frame_timeline::Scope timelineSubmit(profiler::frame_timeline::Event::QUEUE_SUBMIT);
        m_commandQueue->ExecuteCommandLists(1, lists);
    }
    // 描画キューがまだ待っていないコンピュートがあれば、フレームのフェンスの前で待たせる。
    // フレームのフェンスを «このフレームの GPU の仕事がすべて終わった» の印にし、記録メモリと資源をコンピュートが使い終わる前に再利用しないため。
    if (!JoinSubmittedCompute()) {
        AbortFrameRecording();
        return 0;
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
    // コンピュート用リストを閉じ忘れたままフレームが終わったときの後始末。記録を放棄し、フェンスだけは進めて整合を保つ。
    FBZZ_LOG_ERROR("DX12Context: frame ended before the compute recording was closed");
    AbortFrameRecording();
    // 前に提出した区間までは描画フェンスで回収する。
    (void)JoinSubmittedCompute();
    (void)SignalFrameFence();
}

uint64_t DX12FrameSync::SignalFrameFence()
{
    // 描画キューに「ここまで終わったらフェンスをこの値にして」と頼み、今のフレームスロットにその値を覚えさせる。
    // 後でこの値まで進んだかを見れば、このフレームの完了が分かる。
    const uint64_t value = m_nextFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (frame)", m_device)) {
        return 0;
    }
    m_frames[m_frameIndex].fenceValue = value;
    return value;
}

void DX12FrameSync::AbortFrameRecording()
{
    // 記録中のフレームを放棄し、状態を失敗にする。PIX イベントの記録も捨てる。
    m_graphicsPixEvents.Discard(MakeScopeEmitter(m_commandList.Get(), m_graphicsMarkers));
    if (IsComputeListOpen()) {
        m_computePixEvents.Discard(MakeScopeEmitter(m_computeList.Get(), m_computeMarkers));
    }

    // 捨てたリストの遷移が CPU 側の追跡に残るため、同じコンテキストでの記録再開を止める。
    m_recordingPhase = RecordingPhase::FAILED;
}

void DX12FrameSync::Flush()
{
    // GPU の作業がすべて終わるまで待つ (失敗は無視)。資源を解放する前などに使う。
    (void)TryFlush();
}

bool DX12FrameSync::TryFlush()
{
    // GPU の作業がすべて終わるまで待つ。成功したかを返す。
    // フレームを記録中かどうかで待ち方が変わる (記録中のリストはまだ GPU に出していないため)。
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
    // 通常の待機: 新しいフェンス値を予約し、キューに Signal を頼んで、その値まで進むのを待つ。
    const uint64_t value = m_nextFenceValue++;
    return CheckResult(m_commandQueue->Signal(m_fence.Get(), value), "CommandQueue::Signal (flush)", m_device)
        && WaitForFence(value);
}

bool DX12FrameSync::SignalNextFence(uint64_t& outValue, const char* operation)
{
    // 新しいフェンス値を割り当てて、描画キューに Signal を頼む。operation は失敗時のログに出す操作名。
    outValue = m_nextFenceValue++;
    return CheckResult(m_commandQueue->Signal(m_fence.Get(), outValue), operation, m_device);
}

bool DX12FrameSync::WaitForFence(uint64_t value)
{
    // フェンスが value まで進む (GPU がそこまで終わる) のを待つ。
    // まず今の値を見て、終わっていればすぐ戻る。未完了ならイベントを登録して、CPU のスレッドを眠らせて待つ。
    if (!m_fence || !m_fenceEvent) {
        return false;
    }
    // デバイス削除の通知は、フェンスが要求値に到達したという意味ではない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12fence-getcompletedvalue ID3D12Fence::GetCompletedValue の戻り値。
    uint64_t completed = m_fence->GetCompletedValue();
    // フェンスの値が UINT64_MAX になるのはデバイスが削除された (GPU のリセット・ドライバー障害など) とき。待っても進まないので失敗にする。
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: device removed while checking the graphics fence");
        static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "the graphics fence check"));
        return false;
    }
    if (completed >= value) {
        return true;
    }

    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::FENCE_WAIT, context);
    // フェンスが value に達したときに fenceEvent が立つよう登録する。
    if (!CheckResult(m_fence->SetEventOnCompletion(value, m_fenceEvent), "Fence::SetEventOnCompletion", m_device)) {
        return false;
    }
    // イベントが立つまで眠って待つ。INFINITE は時間制限なし (GPU が止まった場合の検出はデバイス削除側が担う)。
    const DWORD waitResult = WaitForSingleObject(m_fenceEvent, INFINITE);
    completed = m_fence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: failed to wait for graphics fence completion (wait=0x%08X, completed=%llu, target=%llu)",
        static_cast<unsigned int>(waitResult), static_cast<unsigned long long>(completed),
        static_cast<unsigned long long>(value));
    static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "the graphics fence wait"));
    return false;
}

bool DX12FrameSync::WaitForSynchronousQueue()
{
    // 描画キューに提出済みの作業 (アップロード用のコピーなど) がすべて終わるまで待つ。
    // フレーム記録中でも使えるよう、描画フェンスとは別の同期専用フェンスで待つ。
    if (!m_commandQueue || !m_synchronousFence || !m_synchronousFenceEvent) {
        return false;
    }
    const uint64_t value = m_nextSynchronousFenceValue++;
    if (!CheckResult(m_commandQueue->Signal(m_synchronousFence.Get(), value),
            "Synchronous Fence::Signal", m_device)) {
        return false;
    }
    // Signal はこのキューに提出済みのアップロードリストの後に並ぶ。記録中の描画リストはその対象外。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-signal ID3D12CommandQueue::Signal.
    uint64_t completed = m_synchronousFence->GetCompletedValue();
    if (completed != UINT64_MAX && completed >= value) {
        return true;
    }
    if (completed == UINT64_MAX) {
        FBZZ_LOG_ERROR("DX12Context: device removed while waiting for the synchronous transfer");
        static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "the synchronous transfer check"));
        return false;
    }
    auto context = profiler::frame_timeline::CurrentContext();
    context.targetSerial = value;
    const profiler::frame_timeline::Scope timelineWait(profiler::frame_timeline::Event::SYNCHRONOUS_FENCE_WAIT, context);
    if (!CheckResult(m_synchronousFence->SetEventOnCompletion(value, m_synchronousFenceEvent),
            "Synchronous Fence::SetEventOnCompletion", m_device)) {
        return false;
    }
    const DWORD waitResult = WaitForSingleObject(m_synchronousFenceEvent, INFINITE);
    completed = m_synchronousFence->GetCompletedValue();
    if (waitResult == WAIT_OBJECT_0 && completed != UINT64_MAX && completed >= value) {
        return true;
    }
    FBZZ_LOG_ERROR("DX12Context: failed to wait for synchronous transfer completion (wait=0x%08X)",
        static_cast<unsigned int>(waitResult));
    static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "the synchronous transfer wait"));
    return false;
}

void DX12FrameSync::DeferRelease(Microsoft::WRL::ComPtr<ID3D12Resource>& resource)
{
    // GPU が使い終わるまで資源の解放を遅らせる。
    // すぐに解放すると、すでに提出済みの命令が参照していた場合に GPU が壊れたメモリを読む。完了フェンス値を付けて保留リストへ入れる。
    if (!resource) {
        return;
    }
    // フレーム記録中は次に Signal される Fence まで GPU 参照が残る。
    // フレーム外では最後に Signal 済みの Fence を待てば安全に解放できる。
    Microsoft::WRL::ComPtr<ID3D12Pageable> pageable;
    resource.As(&pageable);
    resource.Reset();
    m_deferredResources.push_back({std::move(pageable), GetRetirementFenceValue()});
}

void DX12FrameSync::DeferRelease(Microsoft::WRL::ComPtr<ID3D12Heap>& heap)
{
    // ヒープも資源と同じ規則で、GPU が使い終わるまで解放を遅らせる。置いた資源の遅延解放と同じフェンス値で回収される。
    if (!heap) {
        return;
    }
    Microsoft::WRL::ComPtr<ID3D12Pageable> pageable;
    heap.As(&pageable);
    heap.Reset();
    m_deferredResources.push_back({std::move(pageable), GetRetirementFenceValue()});
}

void DX12FrameSync::CollectDeferredReleases()
{
    // 保留リストのうち、GPU の完了が確認できたものを実際に解放する。毎フレーム呼ばれる。
    const uint64_t completed = GetCompletedFenceValue();
    const auto firstPending = std::remove_if(
        m_deferredResources.begin(), m_deferredResources.end(),
        [completed](const DeferredResource& entry) { return entry.fenceValue <= completed; });
    m_deferredResources.erase(firstPending, m_deferredResources.end());
}

uint64_t DX12FrameSync::SplitGraphicsList()
{
    // 記録中の描画リストをいったん閉じて GPU へ提出し、同じリストを Reset して続きを記録できるようにする。
    // 非同期コンピュートへ処理を渡す前に、ここまでの描画を先に出して完了を示すフェンス値を得るために使う。
    if (m_recordingPhase != RecordingPhase::GRAPHICS) {
        return 0;
    }
    // PIX の GPU スコープはコマンドリストをまたげないため、閉じる前に論理スコープを一時停止し、Reset 後に開き直す。
    const auto emit = MakeScopeEmitter(m_commandList.Get(), m_graphicsMarkers);
    // PIX の GPU スコープはリストをまたげないため、Reset 後は論理名からスコープを開き直す。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-close Command-list recording boundary.
    m_graphicsPixEvents.Suspend(emit);
    // GPU 計測は、リストの末尾の時刻を Close の前に記録する必要がある。
    if (m_graphicsListObserver) {
        m_graphicsListObserver->OnGraphicsListClosing();
    }
    if (!CheckResult(m_commandList->Close(), "CommandList::Close (split)", m_device)) {
        AbortFrameRecording();
        (void)SignalFrameFence();
        return 0;
    }

    // ここまで記録した分を GPU へ提出する。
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
                     "CommandList::Reset (split)")) {
        AbortFrameRecording();
        return 0;
    }
    // Reset で全パイプライン状態が落ちた。束縛の記憶を持つ側へ知らせる。
    ++m_graphicsCommandListSerial;
    MarkPipelineStateDirty();
    // 続きのリストの先頭の時刻を、他の命令より先に記録させる。
    if (m_graphicsListObserver) {
        m_graphicsListObserver->OnGraphicsListReopened();
    }
    m_graphicsPixEvents.Resume(emit);
    return value;
}

ID3D12GraphicsCommandList* DX12FrameSync::BeginComputeList(uint64_t waitGraphicsFenceValue)
{
    // 非同期コンピュート用のコマンドリストを開いて返す。使えない環境や段階では nullptr。
    // 描画キューのフェンス値 (waitGraphicsFenceValue) を待ってから始めるよう予約し、描画側の結果をコンピュートが読めるようにする。
    if (!SupportsAsyncCompute() || m_recordingPhase != RecordingPhase::GRAPHICS) {
        return nullptr;
    }
    if (!CheckResult(m_computeList->Reset(m_computeAllocators[m_frameIndex].Get(), nullptr),
                     "ComputeList::Reset")) {
        return nullptr;
    }
    // コンピュートキューに「描画フェンスがこの値になるまで実行を始めないで」と依頼する。GPU 側で順序を付ける待機で、CPU は止まらない。
    if (waitGraphicsFenceValue != 0 && !CheckResult(m_computeQueue->Wait(m_fence.Get(), waitGraphicsFenceValue),
            "ComputeQueue::Wait (graphics)")) {
        // 投入前なので、この区間は描画キューで記録し直せる。
        (void)CheckResult(m_computeList->Close(), "ComputeList::Close (wait failed)");
        return nullptr;
    }
    m_recordingPhase = RecordingPhase::ASYNC_COMPUTE;
    m_computePixEvents.Resume(MakeScopeEmitter(m_computeList.Get(), m_computeMarkers));
    return m_computeList.Get();
}

void DX12FrameSync::EndComputeList()
{
    // コンピュート用リストを閉じてコンピュートキューへ提出し、その完了を表すフェンスを進める。
    // 描画キューはここでは待たない。結果を使う描画の直前に WaitForSubmittedCompute で待つので、その間の描画はコンピュートと重なって走る。
    if (!IsComputeListOpen()) {
        return;
    }
    m_computePixEvents.Discard(MakeScopeEmitter(m_computeList.Get(), m_computeMarkers));
    if (!CheckResult(m_computeList->Close(), "ComputeList::Close", m_device)) {
        AbortFrameRecording();
        // この区間は捨てるが、前に提出した区間までは描画フェンスで回収する。
        (void)JoinSubmittedCompute();
        (void)SignalFrameFence();
        return;
    }

    ID3D12CommandList* lists[] = { m_computeList.Get() };
    m_computeQueue->ExecuteCommandLists(1, lists);
    // コンピュートキューに «ここまで終わったらフェンスをこの値にして» と頼む。描画キューは後でこの値を待つ。
    const uint64_t value = m_nextComputeFenceValue++;
    if (!CheckResult(m_computeQueue->Signal(m_computeFence.Get(), value), "ComputeQueue::Signal", m_device)) {
        AbortFrameRecording();
        return;
    }
    m_pendingComputeFenceValue = value;
    m_computeSubmissionPending = true;
    m_recordingPhase = RecordingPhase::GRAPHICS;
}

bool DX12FrameSync::WaitForSubmittedCompute()
{
    // 描画キューを、提出済みのコンピュートの完了に合流させる。結果を読む描画 (や同じ資源を書く描画) の直前に呼ぶ。
    // 先にここまでの描画を投入してから待つ。待ちはその後に投入する描画にだけ効くので、ここまでの描画はコンピュートと重なって走る。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12commandqueue-wait ID3D12CommandQueue::Wait
    if (!m_computeSubmissionPending) {
        return true;
    }
    if (SplitGraphicsList() == 0) {
        return false;
    }
    if (!JoinSubmittedCompute()) {
        AbortFrameRecording();
        return false;
    }
    return true;
}

bool DX12FrameSync::JoinSubmittedCompute()
{
    // 提出済みのコンピュートに、描画キューを合流させる。
    // EndComputeList で進めたコンピュートのフェンスの値を、描画キューに Wait させる。以降に投入する描画はコンピュートの結果を使える。
    if (!m_computeSubmissionPending) {
        return true;
    }
    // Signal できた値だけを待つ。以降の描画フェンスはコンピュート完了も含む。
    if (!CheckResult(m_commandQueue->Wait(m_computeFence.Get(), m_pendingComputeFenceValue), "CommandQueue::Wait (compute)", m_device)) {
        return false;
    }
    m_computeSubmissionPending = false;
    return true;
}

uint64_t DX12FrameSync::BeginPixEvent(ID3D12GraphicsCommandList* commands,
                                      std::string_view name, uint64_t color)
{
    // 指定したコマンドリストに PIX イベントを開始する。戻り値は終了時に渡すトークン。記録中でないリストには何もせず 0 を返す。
    if (!commands) {
        return 0;
    }
    if (commands == m_computeList.Get() && IsComputeListOpen()) {
        return m_computePixEvents.Begin(name, color, MakeScopeEmitter(commands, m_computeMarkers));
    }
    if (commands == m_commandList.Get() && IsFrameOpen()) {
        return m_graphicsPixEvents.Begin(name, color, MakeScopeEmitter(commands, m_graphicsMarkers));
    }
    return 0;
}

void DX12FrameSync::EndPixEvent(ID3D12GraphicsCommandList* commands, uint64_t token)
{
    // BeginPixEvent で開いたイベントを閉じる。トークン 0 (開いていない) は無視する。
    if (!commands || token == 0) {
        return;
    }
    if (commands == m_computeList.Get()) {
        m_computePixEvents.End(token, MakeScopeEmitter(commands, m_computeMarkers));
    }
    else if (commands == m_commandList.Get()) {
        m_graphicsPixEvents.End(token, MakeScopeEmitter(commands, m_graphicsMarkers));
    }
}

} // namespace fbzz::renderer
