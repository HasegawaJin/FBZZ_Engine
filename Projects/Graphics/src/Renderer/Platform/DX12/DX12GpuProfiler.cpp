/// @file    DX12GpuProfiler.cpp
/// @brief   DirectX 12 の GPU タイムスタンプ計測の初期化・パス/ビュー計測・結果の回収と、PIX マーカーの開閉。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12GpuProfiler.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Util/HResult.hpp>
#include <atomic>
#include <cstdio>

namespace fbzz::renderer {

namespace {
constexpr uint32_t GPU_PROFILER_TIMESTAMPS_PER_PASS = 2; ///< パスの開始と終了で使うクエリ数。
constexpr uint32_t GPU_PROFILER_PIX_FRAME_COLOR = 0xff4878a8u;
constexpr uint32_t GPU_PROFILER_PIX_VIEW_COLOR = 0xff589cb4u;
std::atomic<uint64_t> gpuProfilerDeviceEpochCounter{1}; ///< 初期化ごとに割り当てる GPU 計測デバイスの世代。

} // namespace

bool DX12GpuProfiler::Initialize(ID3D12Device* device, DX12FrameSync& frameSync)
{
    m_device = device;
    m_frameSync = &frameSync;
    m_deviceEpoch = gpuProfilerDeviceEpochCounter.fetch_add(1, std::memory_order_relaxed);
    m_physicalFrameSerial = 0;
    m_recording = false;
    const bool profilerReady = CreateQueryResources();
    m_ledger.Reset(m_deviceEpoch, profilerReady);
    if (!profilerReady) {
        FBZZ_LOG_WARN("DX12Renderer: GPUプロファイラーを初期化できませんでした");
    }
    return profilerReady;
}

void DX12GpuProfiler::Shutdown()
{
    if (m_readback && m_mappedTimestamps) {
        m_readback->Unmap(0, nullptr);
    }
    m_mappedTimestamps = nullptr;
    m_readback.Reset();
    m_queryHeap.Reset();
    m_timestampFrequency = 0;
    m_recording = false;
    m_ledger.Reset(m_deviceEpoch, false);
    m_frameSync = nullptr;
    m_device = nullptr;
}

bool DX12GpuProfiler::CreateQueryResources()
{
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = DX12FrameSync::FRAME_COUNT * MAX_PASSES * GPU_PROFILER_TIMESTAMPS_PER_PASS;
    const HRESULT queryResult = m_device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_queryHeap));
    FBZZ_HR_CHECK(queryResult);
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = static_cast<UINT64>(queryDesc.Count) * sizeof(uint64_t);
    buffer.Height = 1;
    buffer.DepthOrArraySize = 1;
    buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const HRESULT bufferResult = m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&m_readback));
    FBZZ_HR_CHECK(bufferResult);
    void* mapped = nullptr;
    const HRESULT mapResult = m_readback->Map(0, nullptr, &mapped);
    FBZZ_HR_CHECK(mapResult);
    m_mappedTimestamps = static_cast<uint64_t*>(mapped);
    const HRESULT frequencyResult = m_frameSync->GetCommandQueue()->GetTimestampFrequency(&m_timestampFrequency);
    FBZZ_HR_CHECK(frequencyResult);
    return m_timestampFrequency != 0;
}

void DX12GpuProfiler::BeginFrame()
{
    // スロットのフェンス待機が済んでから、前に使ったクエリを回収し、新しい計測を始める。
    Collect();
    m_frameSlot = m_frameSync->GetFrameIndex();
    ++m_physicalFrameSerial;
    m_recording = m_ledger.BeginFrame(m_frameSlot, m_physicalFrameSerial, m_deviceEpoch);
    m_pixViewToken = 0;
    m_pixPassToken = 0;
    m_pixViewName.clear();
    m_pixFrameToken = m_frameSync->BeginPixEvent(m_frameSync->GetCommandList(),
        "Frame physical=" + std::to_string(m_physicalFrameSerial)
            + " device=" + std::to_string(m_deviceEpoch), GPU_PROFILER_PIX_FRAME_COLOR);
}

void DX12GpuProfiler::EndFrameRecording()
{
    if (m_recording) {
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

void DX12GpuProfiler::OnFrameSubmitted(uint64_t submittedFence)
{
    if (m_submitPending) {
        m_ledger.SubmitFrame(m_frameSlot, submittedFence);
    }
    m_submitPending = false;
}

void DX12GpuProfiler::ResolveFrameTimestamps()
{
    const uint32_t passCount = m_ledger.FinishFrame();
    if (passCount == 0 || !m_frameSync->IsFrameOpen()) {
        return;
    }

    // 各フレームスロットに固定のクエリ範囲を割り当て、対応する読み戻し先へコピーする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries Queries
    const uint32_t firstQuery = m_frameSlot * MAX_PASSES * GPU_PROFILER_TIMESTAMPS_PER_PASS;
    const uint32_t queryCount = passCount * GPU_PROFILER_TIMESTAMPS_PER_PASS;
    const auto readbackOffset = static_cast<UINT64>(firstQuery) * sizeof(uint64_t);
    m_frameSync->GetCommandList()->ResolveQueryData(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
        firstQuery, queryCount, m_readback.Get(), readbackOffset);
}

void DX12GpuProfiler::Collect()
{
    if (!m_mappedTimestamps || m_timestampFrequency == 0) {
        return;
    }
    const size_t queryCount = DX12FrameSync::FRAME_COUNT * MAX_PASSES * GPU_PROFILER_TIMESTAMPS_PER_PASS;
    m_ledger.Collect(m_frameSync->GetCompletedFenceValue(),
        {m_mappedTimestamps, queryCount}, m_timestampFrequency);
    if (!m_ledger.GetSnapshot().supported) {
        m_recording = false;
    }
}

void DX12GpuProfiler::BeginPass(const char* name)
{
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
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12GpuProfiler::EndPass(const char* name)
{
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
        m_frameSync->GetCommandList()->EndQuery(m_queryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

bool DX12GpuProfiler::BeginView(const GpuProfilerViewMetadata& metadata)
{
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
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixPassToken);
    m_frameSync->EndPixEvent(m_frameSync->GetCommandList(), m_pixViewToken);
    m_pixPassToken = m_pixViewToken = 0;
    m_pixViewName.clear();
    if (m_recording) {
        m_ledger.EndView();
    }
}

} // namespace fbzz::renderer
