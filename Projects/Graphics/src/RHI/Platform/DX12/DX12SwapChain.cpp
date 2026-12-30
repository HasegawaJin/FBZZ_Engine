/// @file    DX12SwapChain.cpp
/// @brief   DirectX 12 のスワップチェーン・バックバッファ・深度バッファの作成、Present、リサイズの保留と再作成。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12SwapChain.hpp"
#include "DX12CheckResult.hpp"
#include "DX12ObjectNaming.hpp"
#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/FrameTimeline.hpp>
#include <Core/Profiler/ProfileScope.hpp>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

namespace {

/// @note 遮蔽検知の Present-test は実 Present を行わないため、常に同期無しで投げる。
/// Present に渡す同期間隔の値。0 は垂直同期を待たない。
constexpr UINT SWAP_CHAIN_PRESENT_TEST_SYNC_INTERVAL = 0;

} // namespace

bool DX12SwapChain::Initialize(ID3D12Device* device, IDXGIFactory6* factory, ID3D12CommandQueue* presentQueue,
                               HWND hwnd, uint32_t width, uint32_t height)
{
    // スワップチェーン (画面に表示する画像の入れ替え機構) と、それに付随するバッファ・ヒープを作る。
    // バックバッファ (描き込み中の画像) 、RTV (描き込み先の説明書)、深度バッファ (手前奥の判定用) の順に準備する。
    m_device = device;
    m_width = width;
    m_height = height;

    // ティアリング許可 (垂直同期なしで即座に表示できる機能) をこの環境が持つか調べる。
    // 可変リフレッシュレートのディスプレイや、VSync オフでの低遅延表示に使う。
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
    m_presentStatus = PresentStatus::NOT_PRESENTED;
    m_device = nullptr;
}

bool DX12SwapChain::CreateSwapChain(IDXGIFactory6& factory, ID3D12CommandQueue& presentQueue, HWND hwnd)
{
    // スワップチェーン本体を作る。
    // フォーマットは 8 ビット RGBA、バッファ数は BACK_BUFFER_COUNT。FLIP_DISCARD は、表示後の中身を捨ててよい代わりに最も効率が良い入れ替え方式。
    // Present を出すキューは描画キューと同じものを渡す必要がある。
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
            &presentQueue, hwnd, &desc, nullptr, nullptr, &swapChain), "Create swap chain")) {
        return false;
    }
    // Alt+Enter での DXGI 任せの全画面切り替えを無効にする。全画面はエンジン側で管理するため。
    factory.MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    // GetCurrentBackBufferIndex を使える新しいインターフェース (IDXGISwapChain3) へ変換して保持する。
    return CheckResult(swapChain.As(&m_swapChain), "Query IDXGISwapChain3");
}

bool DX12SwapChain::CreateRenderTargetHeaps()
{
    // バックバッファ用の RTV ヒープと、深度用の DSV ヒープを作る。
    // RTV は描き込み先、DSV は深度バッファを GPU に説明するディスクリプター。シェーダーからは見えない専用ヒープで足りる。
    D3D12_DESCRIPTOR_HEAP_DESC rtvDesc{};
    rtvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvDesc.NumDescriptors = BACK_BUFFER_COUNT;
    if (!CheckResult(m_device->CreateDescriptorHeap(&rtvDesc, IID_PPV_ARGS(&m_rtvHeap)), "Create RTV heap")) {
        return false;
    }
    SetObjectName(m_rtvHeap.Get(), "BackBuffer RTV Descriptors");

    D3D12_DESCRIPTOR_HEAP_DESC dsvDesc{};
    dsvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    dsvDesc.NumDescriptors = 1;
    if (!CheckResult(m_device->CreateDescriptorHeap(&dsvDesc, IID_PPV_ARGS(&m_dsvHeap)), "Create DSV heap")) {
        return false;
    }
    SetObjectName(m_dsvHeap.Get(), "BackBuffer DSV Descriptors");
    m_rtvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return true;
}

bool DX12SwapChain::CreateBackBuffers()
{
    // スワップチェーンから各バックバッファを取得し、それぞれに RTV を作って RTV ヒープへ並べる。
    D3D12_CPU_DESCRIPTOR_HANDLE handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t index = 0; index < BACK_BUFFER_COUNT; ++index) {
        if (!CheckResult(m_swapChain->GetBuffer(index, IID_PPV_ARGS(&m_backBuffers[index])),
                         "Get back buffer")) {
            return false;
        }
        SetIndexedObjectName(m_backBuffers[index].Get(), "BackBuffer", index);
        // バックバッファを描き込み先として使うための RTV を、ヒープの対応する位置に作る。nullptr は「資源の設定どおり」を意味する。
        m_device->CreateRenderTargetView(m_backBuffers[index].Get(), nullptr, handle);
        handle.ptr += m_rtvIncrement;
    }
    // 次に描くバックバッファの番号を取得する。
    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    return true;
}

bool DX12SwapChain::CreateDepthBuffer()
{
    // 深度バッファ (ピクセルごとの手前奥の値を持つ画像) を作り、DSV を用意する。
    // D32_FLOAT は 32 ビット浮動小数の深度。DEFAULT ヒープは GPU 専用メモリで最速。
    // 最初の状態を DEPTH_WRITE にし、クリア値を 1.0 (最も奥) にしておくと、最初のクリアが最適化される。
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
            IID_PPV_ARGS(&m_depthBuffer)), "Create depth buffer")) {
        return false;
    }
    SetObjectName(m_depthBuffer.Get(), "BackBuffer Depth");
    // 深度バッファを使うための DSV を作る。
    m_device->CreateDepthStencilView(m_depthBuffer.Get(), nullptr, GetDsv());
    return true;
}

bool DX12SwapChain::CanBeginFrame()
{
    // 休止や画面外描画で Present を呼ばないフレームに前回の成功を持ち越さない。
    m_presentStatus = PresentStatus::NOT_PRESENTED;

    // このフレームを描いてよいかを判定する。ウィンドウが最小化 (大きさ 0) されている間や、他のウィンドウに完全に隠されている間は描かない。
    if (!m_swapChain || m_suspended) {
        return false;
    }
    // 通常は遮蔽中の記録を止める。バッチの画面外出力では Present-test を迂回して処理を続ける。
    if (m_occluded && !m_renderWhenOccluded) {
        // `DXGI_PRESENT_TEST` は実 Present せず可視性だけ確認する。
        // 表示せずに「いま表示できるか」だけを問い合わせる。見えるようになっていたら描画を再開する。
        const HRESULT testResult = m_swapChain->Present(SWAP_CHAIN_PRESENT_TEST_SYNC_INTERVAL, DXGI_PRESENT_TEST);
        if (testResult != S_OK) {
            m_presentStatus = FAILED(testResult) ? PresentStatus::FAILED : PresentStatus::OCCLUDED;
            static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "SwapChain::Present (visibility test)"));
            return false;
        }
        m_occluded = false;
    }
    return true;
}

bool DX12SwapChain::TakePendingResize(uint32_t& outWidth, uint32_t& outHeight)
{
    // 保留していたリサイズの大きさを取り出す。フレームの最初に呼ばれ、取り出すと保留は解除される。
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
    // フレームの最初に、バックバッファへ描ける状態にする命令を記録する。
    m_backBufferIndex = m_swapChain->GetCurrentBackBufferIndex();
    // バックバッファを「表示用」から「描き込み先」の状態へ切り替える (リソースバリア)。切り替えないと表示用の状態のまま描くことになる。
    TransitionBackBuffer(commands, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    const auto rtv = GetCurrentRtv();
    const auto dsv = GetDsv();
    // 描き込み先を、このバックバッファ (RTV) と深度バッファ (DSV) に設定する。FALSE は、複数 RTV を連続した並びとして渡していない (1 つだけ) の意味。
    commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
    // ビューポート (描く画面上の範囲) とシザー矩形 (描画を許す切り抜き範囲) を画面全体に設定する。深度は 0〜1。
    D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(m_width), static_cast<float>(m_height), 0.0f, 1.0f};
    D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
}

void DX12SwapChain::RecordFrameEnd(ID3D12GraphicsCommandList* commands)
{
    // フレームの最後に、バックバッファを表示できる状態へ戻す命令を記録する。
    TransitionBackBuffer(commands, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
}

void DX12SwapChain::Present()
{
    // 描いた画像を画面へ送る (Present)。
    // VSync が有効なら 1 回の更新を待つ。無効でティアリングが使えるなら、待たずに即座に表示する。
    const UINT syncInterval = m_vsync ? 1u : 0u;
    const UINT presentFlags = (!m_vsync && m_allowTearing) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
    // 描画時間の計測用スコープで Present の所要時間を測る。Present は VSync で待つので時間がかかりうる。
    HRESULT presentResult;
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::Present");
        const profiler::frame_timeline::Scope timelinePresent(profiler::frame_timeline::Event::PRESENT, {}, syncInterval);
        presentResult = m_swapChain->Present(syncInterval, presentFlags);
    }
    if (presentResult == DXGI_STATUS_OCCLUDED) {
        // 遮蔽開始。次フレームは `BeginFrame` の Present-test 復帰待ちへ回す (エラーではない)。
        m_occluded = true;
        m_presentStatus = PresentStatus::OCCLUDED;
    } else if (FAILED(presentResult)) {
        m_presentStatus = PresentStatus::FAILED;
        const HRESULT removedReason = m_device ? m_device->GetDeviceRemovedReason() : presentResult;
        FBZZ_LOG_ERROR("DX12Context: Present failed (HRESULT=0x%08X, RemovedReason=0x%08X)",
                       static_cast<unsigned int>(presentResult),
                       static_cast<unsigned int>(removedReason));
        static_cast<void>(dred::ReportIfDeviceRemoved(m_device, "SwapChain::Present"));
    } else {
        m_occluded = false;
        m_presentStatus = presentResult == S_OK ? PresentStatus::PRESENTED : PresentStatus::NOT_PRESENTED;
    }
}

bool DX12SwapChain::RequestResize(uint32_t width, uint32_t height, bool frameOpen)
{
    // ウィンドウの大きさ変更の要求を受け、いま作り直してよいかを返す。
    // コマンドを記録中 (frameOpen) なら、使用中のバッファを壊さないよう保留して次のフレームで行う。大きさ 0 (最小化) は描画を止める。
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
    // バッファの大きさを実際に変更する。ResizeBuffers を呼ぶ前に、バックバッファと深度バッファへの参照をすべて手放す必要がある。
    m_depthBuffer.Reset();
    for (auto& buffer : m_backBuffers) {
        buffer.Reset();
    }
    // ティアリング許可のフラグは作成時と同じ値を渡す必要がある。
    const UINT flags = m_allowTearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    if (!CheckResult(m_swapChain->ResizeBuffers(BACK_BUFFER_COUNT, width, height, BACK_BUFFER_FORMAT, flags),
                     "SwapChain::ResizeBuffers", m_device)) {
        return false;
    }
    m_width = width;
    m_height = height;
    return CreateBackBuffers() && CreateDepthBuffer();
}

void DX12SwapChain::TransitionBackBuffer(ID3D12GraphicsCommandList* commands, D3D12_RESOURCE_STATES before,
                                         D3D12_RESOURCE_STATES after)
{
    // 現在のバックバッファの状態を before から after へ切り替えるリソースバリアを記録する。
    // バリアは、GPU に「この資源の用途が変わるので、前の作業が終わってから次を始めて」と伝える命令。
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
    // 現在のバックバッファの RTV のハンドルを返す。先頭から番号 × 1 つ分のサイズだけ進めた位置。
    auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(m_backBufferIndex) * m_rtvIncrement;
    return handle;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12SwapChain::GetDsv() const
{
    // 深度バッファの DSV のハンドルを返す。DSV ヒープは 1 つしか持たないので先頭になる。
    return m_dsvHeap->GetCPUDescriptorHandleForHeapStart();
}

} // namespace fbzz::renderer
