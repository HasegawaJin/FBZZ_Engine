/// @file    DX12RendererProfiler.cpp
/// @brief   DirectX 12 の描画器の GPU タイムスタンプ計測の初期化・パス/ビュー計測・結果の回収 (IGpuProfiler)。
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
constexpr uint32_t TIMESTAMPS_PER_GPU_PASS = 2; ///< パスの開始と終了で使うクエリ数。
constexpr uint32_t PIX_VIEW_COLOR = 0xff589cb4u;

} // namespace

void DX12Renderer::ResolveFrameTimestamps(uint32_t frameIndex)
{
    const uint32_t passCount = m_gpuProfilerLedger.FinishFrame();
    if (passCount == 0 || !m_context.IsFrameOpen()) {
        return;
    }

    // 各フレームスロットに固定のクエリ範囲を割り当て、対応する読み戻し先へコピーする。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries Queries
    const uint32_t firstQuery = frameIndex * GPU_MAX_PASSES * TIMESTAMPS_PER_GPU_PASS;
    const uint32_t queryCount = passCount * TIMESTAMPS_PER_GPU_PASS;
    const auto readbackOffset = static_cast<UINT64>(firstQuery) * sizeof(uint64_t);
    m_context.GetCommandList()->ResolveQueryData(m_gpuQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP,
        firstQuery, queryCount, m_gpuReadback.Get(), readbackOffset);
}

bool DX12Renderer::InitializeGpuProfiler()
{
    D3D12_QUERY_HEAP_DESC queryDesc{};
    queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    queryDesc.Count = DX12Context::FRAME_COUNT * GPU_MAX_PASSES * TIMESTAMPS_PER_GPU_PASS;
    const HRESULT queryResult = m_context.GetDevice()->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&m_gpuQueryHeap));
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
    const HRESULT bufferResult = m_context.GetDevice()->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&m_gpuReadback));
    FBZZ_HR_CHECK(bufferResult);
    void* mapped = nullptr;
    const HRESULT mapResult = m_gpuReadback->Map(0, nullptr, &mapped);
    FBZZ_HR_CHECK(mapResult);
    m_gpuMappedTimestamps = static_cast<uint64_t*>(mapped);
    const HRESULT frequencyResult = m_context.GetCommandQueue()->GetTimestampFrequency(&m_gpuTimestampFrequency);
    FBZZ_HR_CHECK(frequencyResult);
    return m_gpuTimestampFrequency != 0;
}

void DX12Renderer::GpuProfBeginFrame()
{
    // 旧 API は互換 no-op。物理 BeginFrame だけが query 領域を開始する。
}

void DX12Renderer::GpuProfBeginPass(const char* name)
{
    // 描画中に作られた PSO をどのパスが作ったか数えられるよう、現在のパス名を覚える。
    m_psoCache.SetDiagnosticPassName(name ? name : "");
    if (!m_context.IsFrameOpen()) {
        return;
    }
    // タイムスタンプの容量やリストの分割に関係なく、PIX ではパス名を確認できるようにする。
    m_context.EndPixEvent(m_context.GetCommandList(), m_pixPassToken);
    m_pixPassToken = m_context.BeginPixEvent(m_context.GetCommandList(), name ? name : "Unknown");
    if (!m_gpuProfilerRecording) {
        return;
    }
    uint32_t query = 0;
    if (m_gpuProfilerLedger.BeginPass(name ? name : "Unknown", query)) {
        m_gpuPassListSerial = m_context.GetGraphicsCommandListSerial();
        m_context.GetCommandList()->EndQuery(m_gpuQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12Renderer::GpuProfEndPass(const char* name)
{
    m_psoCache.SetDiagnosticPassName({});
    m_context.EndPixEvent(m_context.GetCommandList(), m_pixPassToken);
    m_pixPassToken = 0;
    if (!m_gpuProfilerRecording || !m_context.IsFrameOpen()) {
        return;
    }
    if (m_gpuPassListSerial != m_context.GetGraphicsCommandListSerial()) {
        // 別 list の timestamp 比較は stable power 未設定では保証されないため、分割・別キュー区間を未計測にする。
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/queries Differences in Queries: disjoint timestamps
        m_gpuProfilerLedger.CancelOpenPass();
        return;
    }
    uint32_t query = 0;
    if (m_gpuProfilerLedger.EndPass(name ? name : "Unknown", query)) {
        m_context.GetCommandList()->EndQuery(m_gpuQueryHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query);
    }
}

void DX12Renderer::GpuProfEndFrame()
{
    // 旧 API は互換 no-op。Resolve と提出 Fence の捕捉は物理 EndFrame に閉じる。
}

void DX12Renderer::GpuProfCollect()
{
    if (!m_gpuMappedTimestamps || m_gpuTimestampFrequency == 0) {
        return;
    }
    const size_t queryCount = DX12Context::FRAME_COUNT * GPU_MAX_PASSES * TIMESTAMPS_PER_GPU_PASS;
    m_gpuProfilerLedger.Collect(m_context.GetCompletedFenceValue(),
        {m_gpuMappedTimestamps, queryCount}, m_gpuTimestampFrequency);
    if (!m_gpuProfilerLedger.GetSnapshot().supported) {
        m_gpuProfilerRecording = false;
    }
}

bool DX12Renderer::GpuProfBeginView(const GpuProfilerViewMetadata& metadata)
{
    if (!m_context.IsFrameOpen() || m_pixViewToken != 0 || m_pixPassToken != 0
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
    m_pixViewToken = m_context.BeginPixEvent(m_context.GetCommandList(), m_pixViewName, PIX_VIEW_COLOR);
    if (m_gpuProfilerRecording) {
        m_gpuProfilerLedger.BeginView(metadata);
    }
    // タイムスタンプを取れない場合にも、PIX のビューが開いていれば呼び出し側はパス名を記録できる。
    return m_pixViewToken != 0;
}

void DX12Renderer::GpuProfEndView()
{
    m_context.EndPixEvent(m_context.GetCommandList(), m_pixPassToken);
    m_context.EndPixEvent(m_context.GetCommandList(), m_pixViewToken);
    m_pixPassToken = m_pixViewToken = 0;
    m_pixViewName.clear();
    if (m_gpuProfilerRecording) {
        m_gpuProfilerLedger.EndView();
    }
}

} // namespace fbzz::renderer
