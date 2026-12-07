/// @file    DX12SwapChain.cpp
/// @brief   DirectX 12 のスワップチェーン・バックバッファ・深度バッファの作成、Present、リサイズの保留と再作成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12SwapChain.hpp"
#include "DX12CheckResult.hpp"
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @note 遮蔽検知の Present-test は実 Present を行わないため、常に同期無しで投げる。
constexpr UINT SWAP_CHAIN_PRESENT_TEST_SYNC_INTERVAL = 0;

} // namespace

bool DX12SwapChain::Initialize(ID3D12Device* device, IDXGIFactory6* factory, ID3D12CommandQueue* presentQueue,
                               HWND hwnd, uint32_t width, uint32_t height)
{
    m_device = device;
    m_width = width;
    m_height = height;

    BOOL tearing = FALSE;
    m_allowTearing = SUCCEEDED(factory->CheckFeatureSupport(
        DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing;
    FBZZ_LOG_INFO("DX12Context: Present VSync=%s / tearing=%s",
                  m_vsync ? "ON" : "OFF", m_allowTearing ? "ON" : "OFF");

    if (!CreateSwapChain(*factory, *presentQueue, hwnd)) {
        return false;
    }
    if (!CreateRenderTargetHeaps()) {
        return false;
    }
    return CreateBackBuffers() && CreateDepthBuffer();
}

void DX12SwapChain::Shutdown()
{
    m_depthBuffer.Reset();
    for (auto& buffer : m_backBuffers) {
        buffer.Reset();
    }
    m_dsvHeap.Reset();
    m_rtvHeap.Reset();
    m_swapChain.Reset();
    m_device = nullptr;
}

bool DX12SwapChain::CreateSwapChain(IDXGIFactory6& factory, ID3D12CommandQueue& presentQueue, HWND hwnd)
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_width;
    desc.Height = m_height;
    desc.Format = BACK_BUFFER_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = BACK_BUFFER_COUNT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain;
    if (!CheckResult(factory.CreateSwapChainForHwnd(
            &presentQueue, hwnd, &desc, nullptr, nullptr, &swapChain), "SwapChain の生成")) {
        return false;
    }
    factory.MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    return CheckResult(swapChain.As(&m_swapChain), "IDXGISwapChain3 の取得");
}

bool DX12SwapChain::CreateRenderTargetHeaps()
{
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = BACK_BUFFER_COUNT;
    if (!CheckResult(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "RTV Heap の生成")) {
        return false;
    }

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDesc.NumDescriptors = 1;
    if (!CheckResult(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "DSV Heap の生成")) {
        return false;
    }
    m_rtvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return true;
}

bool DX12SwapChain::CreateBackBuffers()
{
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t index = 0; index < BACK_BUFFER_COUNT; ++index) {
        if (!CheckResult(m_swapChain->GetBuffer(index, IID_PPV_ARGS(&m_backBuffers[index])),
                         "BackBuffer の取得")) {
            return false;
        }
        m_device->CreateRenderTargetView(m_backBuffers[index].Get(), nullptr, handle);
        handle.ptr += m_rtvIncrement;
    }
    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    return true;
}

bool DX12SwapChain::CreateDepthBuffer()
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = m_width;
    desc.Height = m_height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DEPTH_FORMAT;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DEPTH_FORMAT;
    clear.DepthStencil.Depth = 1.0f;
    if (!CheckResult(m_device->CreateCommittedResource(
            &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear,
            IID_PPV_ARGS(&m_depthBuffer)), "DepthBuffer の生成")) {
        return false;
    }
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), nullptr, GetDsv());
    return true;
}

bool DX12SwapChain::CanBeginFrame()
{
    if (!m_swapChain || m_suspended) {
        return false;
    }
    // 通常は遮蔽中の記録を止める。バッチの画面外出力では Present-test を迂回して処理を続ける。
    if (m_occluded && !m_renderWhenOccluded) {
        // `DXGI_PRESENT_TEST` は実 Present せず可視性だけ確認する。
        if (m_swapChain->Present(SWAP_CHAIN_PRESENT_TEST_SYNC_INTERVAL, DXGI_PRESENT_TEST) != S_OK) {
            return false;
        }
        m_occluded = false;
    }
    return true;
}

bool DX12SwapChain::TakePendingResize(uint32_t& outWidth, uint32_t& outHeight)
{
    if (!m_resizePending) {
        return false;
    }
    outWidth = m_pendingWidth;
    outHeight = m_pendingHeight;
    m_resizePending = false;
    return true;
}

void DX12SwapChain::RecordFrameStart(ID3D12GraphicsCommandList* commands)
{
    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    TransitionBackBuffer(commands, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv = GetCurrentRtv();
    const auto dsv = GetDsv();
    commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
}

void DX12SwapChain::RecordFrameEnd(ID3D12GraphicsCommandList* commands)
{
    TransitionBackBuffer(commands, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
}

void DX12SwapChain::Present()
{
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
}

bool DX12SwapChain::RequestResize(uint32_t width, uint32_t height, bool frameOpen)
{
    if (!m_swapChain) {
        return false;
    }
    if (width == 0 || height == 0) {
        m_suspended = true;
        m_pendingWidth = width;
        m_pendingHeight = height;
        return false;
    }
    m_suspended = false;
    if (width == m_width && height == m_height) {
        // リサイズドラッグ中は 1 フレームに何度も `WM_SIZE` が届く。途中サイズで
        // `m_resizePending` を立てた後に元の寸法へ戻された場合、ここで素通しすると
        // 古い中間サイズが次の `BeginFrame` で適用されてしまう。
        m_resizePending = false;
        return false;
    }
    if (frameOpen) {
        m_resizePending = true;
        m_pendingWidth = width;
        m_pendingHeight = height;
        return false;
    }
    m_resizePending = false;
    return true;
}

bool DX12SwapChain::ResizeBuffers(uint32_t width, uint32_t height)
{
    m_depthBuffer.Reset();
    for (auto& buffer : m_backBuffers) {
        buffer.Reset();
    }
    const UINT flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (!CheckResult(m_swapChain->ResizeBuffers(BACK_BUFFER_COUNT, width, height, BACK_BUFFER_FORMAT, flags),
                     "SwapChain::ResizeBuffers")) {
        return false;
    }
    m_width = width;
    m_height = height;
    return CreateBackBuffers() && CreateDepthBuffer();
}

void DX12SwapChain::TransitionBackBuffer(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES before,
                                         D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = m_backBuffers[m_backBufferIndex].Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = before;
    barrier.Transition.StateAfter = after;
    commands->ResourceBarrier(1, &barrier);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12SwapChain::GetCurrentRtv() const
{
    auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(m_backBufferIndex) * m_rtvIncrement;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12SwapChain::GetDsv() const
{
    return m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
}

} // namespace fbzz::renderer
