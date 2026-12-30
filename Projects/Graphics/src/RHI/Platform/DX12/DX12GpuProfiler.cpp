/// @file    DX12GpuProfiler.cpp
/// @brief   DirectX 12 の GPU タイムスタンプ計測の初期化・パス/ビュー計測・結果の回収と、PIX マーカーの開閉。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12GpuProfiler.hpp"
#include "DX12ObjectNaming.hpp"
#include "DX12ResourceDescs.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include <atomic>
#include <cstdio>

namespace fbzz::renderer {

namespace {
/// GPU の実行時間は「タイムスタンプ」(GPU が書き込む時刻の値) を 2 点取り、その差で測る。1 区間につき開始と終了の 2 個。
constexpr uint32_t GPU_PROFILER_TIMESTAMPS_PER_INTERVAL = 2; ///< パスまたはコマンドリスト 1 つの開始と終了で使うクエリ数。
/// 全フレームスロットの、パス用とコマンドリスト用を合わせたクエリ数。
constexpr uint32_t GPU_PROFILER_QUERY_COUNT = GpuProfilerLedger::TimestampCount(DX12FrameSync::FRAME_COUNT);
/// PIX (Microsoft の GPU デバッグツール) の画面でフレームとビューを見分けやすくするためのイベント色 (ARGB)。
constexpr uint32_t GPU_PROFILER_PIX_FRAME_COLOR = 0xff4878a8u;
constexpr uint32_t GPU_PROFILER_PIX_VIEW_COLOR = 0xff589cb4u;
/// 初期化のたびに増える番号。デバイスを作り直した後に、古い世代の計測結果を混ぜないために使う。
std::atomic<uint64_t> gpuProfilerDeviceEpochCounter{1}; ///< 初期化ごとに割り当てる GPU 計測デバイスの世代。

} // namespace

bool DX12GpuProfiler::Initialize(ID3D12Device* device, DX12FrameSync& frameSync)
{
    // GPU 時間計測の初期化。起動時とデバイス作り直し時に呼ばれる。
    // クエリ用の資源を作り、使えなければ「計測は非対応」として台帳を初期化する (描画自体は続けられる)。
    m_device = device;
    m_frameSync = &frameSync;
    // この初期化の世代番号を取得する。
    m_deviceEpoch = gpuProfilerDeviceEpochCounter.fetch_add(1, std::memory_order_relaxed);
    m_physicalFrameSerial = 0;
    m_recording = false;
    // タイムスタンプクエリのヒープと読み戻しバッファを作る。
    const bool profilerReady = CreateQueryResources();
    m_ledger.Reset(m_deviceEpoch, profilerReady);
    if (!profilerReady) {
        FBZZ_LOG_WARN("DX12Renderer: GPU profiler could not be initialized");
    }
    // 非同期コンピュートとの合流でリストが割れたときも、リストごとの時間を測れるように通知を受け取る。
    frameSync.SetGraphicsListObserver(profilerReady ? this : nullptr);
    return profilerReady;
}

void DX12GpuProfiler::Shutdown()
{
    // 計測用の資源を解放する。読み戻しバッファは Map したままなので、先に Unmap する。
    if (m_readback && m_mappedTimestamps) {
        m_readback->Unmap(0, nullptr);
    }
    m_mappedTimestamps = nullptr;
    m_readback.Reset();
    m_queryHeap.Reset();
    m_timestampFrequency = 0;
    m_recording = false;
    m_ledger.Reset(m_deviceEpoch, false);
    if (m_frameSync) {
        m_frameSync->SetGraphicsListObserver(nullptr);
    }
    m_frameSync = nullptr;
    m_device = nullptr;
}

bool DX12GpuProfiler::CreateQueryResources()
{
    // タイムスタンプ計測に必要な GPU 資源を 3 つ用意する。
    // (1) クエリヒープ: GPU が時刻を書き込む場所 (2) 読み戻しバッファ: その値を CPU が読める形で受け取る場所
    // (3) タイムスタンプの周波数: 値を秒に直すための 1 秒あたりのカウント数。
    // クエリヒープの設定。種類は TIMESTAMP。
    // 数はフレームスロット × (パス上限 + コマンドリスト上限) × 2 点。フレームごとに別の範囲を使うので、前のフレームの結果を読む前に上書きされない。
    // @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = GPU_PROFILER_QUERY_COUNT;
    const HRESULT queryResult = m_device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_queryHeap));
    FBZZ_HR_CHECK(queryResult);
    SetObjectName(m_queryHeap.Get(), "GPU Profiler Timestamps");
    // 読み戻し用バッファを置くヒープの種類。READBACK は GPU が書いて CPU が読むためのメモリ。
    D3D12_HEAP_PROPERTIES heap = HeapProps(D3D12_HEAP_TYPE_READBACK);
    D3D12_RESOURCE_DESC buffer = MakeBufferResourceDesc(static_cast<UINT64>(queryDesc.Count) * sizeof(uint64_t));
    // 読み戻しバッファ (1 次元のバッファ) を作る。サイズはクエリ数 × 8 バイト (タイムスタンプは 64 ビット)。
    // コピー先 (COPY_DEST) の状態で作るのは、READBACK ヒープの資源はこの状態で固定されているため。
    const HRESULT bufferResult = m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&m_readback));
    FBZZ_HR_CHECK(bufferResult);
    SetObjectName(m_readback.Get(), "GPU Profiler Readback");
    void* mapped = nullptr;
    // バッファを CPU のメモリ空間へ対応付け (Map) したままにして、毎フレーム直接読めるようにする。
    const HRESULT mapResult = m_readback->Map(0, nullptr, &mapped);
    FBZZ_HR_CHECK(mapResult);
    m_mappedTimestamps = static_cast<uint64_t*>(mapped);
    // コマンドキューのタイムスタンプ周波数を取得する。時刻の差をこの値で割ると秒になる。
    const HRESULT frequencyResult = m_frameSync->GetCommandQueue()->GetTimestampFrequency(&m_timestampFrequency);
    FBZZ_HR_CHECK(frequencyResult);
    return m_timestampFrequency != 0;
}

void DX12GpuProfiler::BeginFrame()
{
    // フレームの計測開始。フレームの最初に呼ばれる。
    // 前回このスロットで記録した結果を先に回収してから、新しい計測の台帳を開き、PIX にフレーム全体のイベントを開始する。
    // スロットのフェンス待機が済んでから、前に使ったクエリを回収し、新しい計測を始める。
    Collect();
    m_frameSlot = m_frameSync->GetFrameIndex();
    ++m_physicalFrameSerial;
    m_recording = m_ledger.BeginFrame(m_frameSlot, m_physicalFrameSerial, m_deviceEpoch);
    // フレーム最初の描画リストの先頭の時刻を記録する。ここから EndFrameRecording までが、このリストの実行時間になる。
    OnGraphicsListReopened();
    m_pixViewToken = 0;
    m_pixPassToken = 0;
    m_pixViewName.clear();
    m_pixFrameToken = m_frameSync->BeginPixEvent(m_frameSync->GetCommandList(),
        "Frame physical=" + std::to_string(m_physicalFrameSerial)
            + " device=" + std::to_string(m_deviceEpoch), GPU_PROFILER_PIX_FRAME_COLOR);
}

void DX12GpuProfiler::EndFrameRecording()
{
    // フレームの記録終了 (コマンドリストを閉じる前)。
    // 計測値を読み戻しバッファへ書き出す命令を積み、開きっぱなしの PIX イベントを閉じる。
    if (m_recording) {
        // 最後の描画リストの末尾の時刻を記録してから、全部の時刻を書き出す。
        OnGraphicsListClosing();
        ResolveFrameTimestamps();
    }
    // 提出後に台帳へフェンスを結び付けるため、計測していたかを残してから記録中の印を下ろす。
    m_submitPending = m_recording;
    m_recording = false;

    // コマンドリストを閉じる前に、残っている PIX イベントを内側から閉じる。
    auto* commands = m_frameSync->GetCommandList();
    m_frameSync->EndPixEvent(commands, m_pixPassToken);
    m_frameSync->EndPixEvent(commands, m_pixViewToken);
    m_frameSync->EndPixEvent(commands, m_pixFrameToken);
    m_pixPassToken = 0;
    m_pixViewToken = 0;
    m_pixFrameToken = 0;
    m_pixViewName.clear();
}

void DX12GpuProfiler::OnFrameSubmitted(uint64_t submittedFence, const GpuBarrierStats& barriers)
{
    // コマンドを GPU へ提出した後に呼ぶ。このフレームの結果がいつ読めるようになるかを示すフェンス値と、出したバリアの数を台帳へ結び付ける。
    if (m_submitPending) {
        m_ledger.SubmitFrame(m_frameSlot, submittedFence, barriers);
    }
    m_submitPending = false;
}

void DX12GpuProfiler::OnGraphicsListReopened()
{
    // 描画リストの先頭に「ここで時刻を記録」を積む。フレームの最初と、フレームの途中でリストを割った後に呼ばれる。
    // リストをまたぐと時刻を比べられないので、リストごとに開始と終了を取り、差だけを後で足し合わせる。
    if (!m_recording || !m_frameSync->IsFrameOpen()) {
        return;
    }
    uint32_t query = 0;
    if (m_ledger.BeginCommandList(query)) {
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12GpuProfiler::OnGraphicsListClosing()
{
    // 描画リストの末尾に時刻を記録する。リストを閉じると命令を積めなくなるので、Close の直前に呼ばれる。
    if (!m_recording || !m_frameSync->IsFrameOpen()) {
        return;
    }
    uint32_t query = 0;
    if (m_ledger.EndCommandList(query)) {
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12GpuProfiler::ResolveFrameTimestamps()
{
    // このフレームで取ったタイムスタンプを、読み戻しバッファへコピーする命令 (ResolveQueryData) を記録する。
    // クエリヒープの中身は直接 CPU から読めないので、この命令で CPU が読める場所へ移す。
    const uint32_t passCount = m_ledger.FinishFrame();
    // コマンドを記録中でないなら、書き出す命令を積めない。
    if (!m_frameSync->IsFrameOpen()) {
        return;
    }

    // 各フレームスロットに固定のクエリ範囲を割り当て、対応する読み戻し先へコピーする。
    // 書き込んでいないクエリを読み戻すと不定値になるので、記録し終えた区間の数だけを対象にする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries Queries
    const auto resolve = [this](uint32_t firstQuery, uint32_t intervalCount) {
        if (intervalCount == 0) {
            return;
        }
        const auto readbackOffset = static_cast<UINT64>(firstQuery) * sizeof(uint64_t);
        m_frameSync->GetCommandList()->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
            firstQuery, intervalCount * GPU_PROFILER_TIMESTAMPS_PER_INTERVAL, m_readback.Get(), readbackOffset);
    };
    // パスの時刻と、コマンドリストの時刻は、ヒープの別の範囲に並んでいる。
    resolve(m_frameSlot * MAX_PASSES * GPU_PROFILER_TIMESTAMPS_PER_INTERVAL, passCount);
    resolve(m_ledger.FirstCommandListTimestamp(m_frameSlot), m_ledger.CommandListCount(m_frameSlot));
}

void DX12GpuProfiler::Collect()
{
    // GPU が書き終えたフレームの計測結果を読み、台帳へ取り込む。
    // 完了済みのフェンス値を渡して、まだ GPU が終わっていないフレームの値を読まないようにする。
    if (!m_mappedTimestamps || m_timestampFrequency == 0) {
        return;
    }
    m_ledger.Collect(m_frameSync->GetCompletedFenceValue(),
        {m_mappedTimestamps, GPU_PROFILER_QUERY_COUNT}, m_timestampFrequency);
    if (!m_ledger.GetSnapshot().supported) {
        m_recording = false;
    }
}

void DX12GpuProfiler::BeginPass(const char* name)
{
    // パスの計測開始。PIX にパス名を出し、計測が有効ならコマンドリストへ「ここで時刻を記録」(EndQuery) を積む。
    if (!m_frameSync->IsFrameOpen()) {
        return;
    }
    // タイムスタンプの容量やリストの分割に関係なく、PIX ではパス名を確認できるようにする。
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixPassToken);
    m_pixPassToken = m_frameSync->BeginPixEvent(m_frameSync->GetCommandList(), name ? name : "Unknown");
    if (!m_recording) {
        return;
    }
    uint32_t query = 0;
    if (m_ledger.BeginPass(name ? name : "Unknown", query)) {
        m_passListSerial = m_frameSync->GetGraphicsCommandListSerial();
        // GPU がこの命令に到達した時点の時刻を、クエリ番号 query の場所へ書き込ませる。
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12GpuProfiler::EndPass(const char* name)
{
    // パスの計測終了。終了側のタイムスタンプを記録する。開始と別のコマンドリストになっていたら、時刻を比べられないので未計測にする。
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixPassToken);
    m_pixPassToken = 0;
    if (!m_recording || !m_frameSync->IsFrameOpen()) {
        return;
    }
    if (m_passListSerial != m_frameSync->GetGraphicsCommandListSerial()) {
        // 別 list の timestamp 比較は stable power 未設定では保証されないため、分割・別キュー区間を未計測にする。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries Differences in Queries: disjoint timestamps
        m_ledger.CancelOpenPass();
        return;
    }
    uint32_t query = 0;
    if (m_ledger.EndPass(name ? name : "Unknown", query)) {
        // パス終了の時刻を記録する。
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

bool DX12GpuProfiler::BeginView(const GpuProfilerViewMetadata& metadata)
{
    // カメラ (ビュー) 単位の区間を始める。PIX の表示用にビューの情報を 1 つの名前文字列へまとめる。
    // 別のビューやパスが開いている最中、または大きさ 0 のときは開始しない。
    if (!m_frameSync->IsFrameOpen() || m_pixViewToken != 0 || m_pixPassToken != 0
        || metadata.width == 0 || metadata.height == 0) {
        return false;
    }
    char name[384]{};
    std::snprintf(name, sizeof(name),
        "View=%llu appFrame=%llu scene=%llu plan=%llu resources=%llu output=%u:%u extent=%ux%u",
        static_cast<unsigned long long>(metadata.viewId),
        static_cast<unsigned long long>(metadata.applicationFrameSerial),
        static_cast<unsigned long long>(metadata.sceneGeneration),
        static_cast<unsigned long long>(metadata.planGeneration),
        static_cast<unsigned long long>(metadata.resourceEpoch),
        metadata.outputId, metadata.outputGeneration, metadata.width, metadata.height);
    m_pixViewName = name;
    m_pixViewToken = m_frameSync->BeginPixEvent(m_frameSync->GetCommandList(), m_pixViewName, GPU_PROFILER_PIX_VIEW_COLOR);
    if (m_recording) {
        m_ledger.BeginView(metadata);
    }
    // タイムスタンプを取れない場合にも、PIX のビューが開いていれば呼び出し側はパス名を記録できる。
    return m_pixViewToken != 0;
}

void DX12GpuProfiler::EndView()
{
    // ビュー単位の区間を終える。開いているパスの PIX イベントも先に閉じる。
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixPassToken);
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixViewToken);
    m_pixPassToken = m_pixViewToken = 0;
    m_pixViewName.clear();
    if (m_recording) {
        m_ledger.EndView();
    }
}

} // namespace fbzz::renderer
