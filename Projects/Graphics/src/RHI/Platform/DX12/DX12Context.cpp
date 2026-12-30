/// @file    DX12Context.cpp
/// @brief   部品の初期化・終了の順序、コマンドシグネチャの作成、フレームの開始・終了・リサイズの組み立て。
/// @author  Hasegawa Jin
/// @date    2026-07-15
#include "DX12Context.hpp"
#include "DX12DeviceRemovedReport.hpp"
#include "DX12ObjectNaming.hpp"
#include <Core/Profiler/ProfileScope.hpp>
#include <Windows.h>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Platform/RuntimePackageValidation.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <filesystem>
#include <iterator>
#include <string>

namespace fbzz::renderer {

DX12Context::~DX12Context()
{
    // 破棄時に全部品を終了する。
    Shutdown();
}

bool DX12Context::Initialize(HWND hwnd, uint32_t width, uint32_t height)
{
    // DX12 を使うための土台を、依存の順に 6 段階で作る。
    // (1) ファクトリーとデバイス (2) キューとコマンドリストとフェンス (3) スワップチェーン (4) ディスクリプターヒープ
    // (5) アップロードキュー (6) コマンドシグネチャ。どこかで失敗したらその段階名をログに残して false を返す。
    FBZZ_LOG_INFO("DX12Context::Initialize: started (%ux%u)", width, height);

    // 実行ファイル自身のパスを取得し、Agility SDK (OS と別に配る新しい D3D12) のパッケージが正しく置かれているか検査する。
    // 32768 は Windows のパス長の上限 (拡張パスの最大文字数)。
    wchar_t hostPath[32768]{};
    const DWORD hostLength = GetModuleFileNameW(nullptr, hostPath, static_cast<DWORD>(std::size(hostPath)));
    std::string reason;
    if (!hostLength || hostLength >= std::size(hostPath)
        || !ValidateGraphicsRuntimePackage(std::filesystem::path(hostPath), reason)) {
        FBZZ_LOG_ERROR("DX12Context: Agility package validation failed: %s", reason.c_str());
        return false;
    }
    std::error_code packageError;
    // GPU 検証 (Debug Layer) を明示的に要求されたのに、必要な DLL が無いなら、黙って検証なしで動くより起動失敗として知らせる。
    if (gpuvalidation::IsExplicitlyRequested()
        && !std::filesystem::is_regular_file(std::filesystem::path(hostPath).parent_path() / "D3D12/d3d12SDKLayers.dll", packageError)) {
        FBZZ_LOG_ERROR("DX12Context: FBZZ_GPU_VALIDATION=1 requires D3D12/d3d12SDKLayers.dll beside the host");
        return false;
    }
    // D3D12 の読み込み方 (Agility のパスなど) を設定する。デバイス作成より前に行う必要がある。
    if (!gpuvalidation::InitializeD3D12()) {
        return false;
    }
    // GPU が落ちたときに原因を残せるよう、進み具合とページフォルトの記録を有効にする。これもデバイス作成より前に行う。
    dred::Enable();
    FBZZ_LOG_INFO("DX12Context: requested Agility %s (SDK=%u), validation=%s",
        runtimecontract::PACKAGE_VERSION, runtimecontract::SDK_VERSION, gpuvalidation::IsActive() ? "active" : "inactive");

    // 各ステップの成否をログに残す。起動時サイレントクラッシュの切り分け用に、
    // 「直前に出た INFO の次の段階で落ちている」と特定できるようにする。
    // 順序は部品の依存で決まる: SwapChain は FrameSync の DIRECT キューを、DescriptorHeaps と UploadQueue は FrameSync を借用する。
    // (1) DXGI ファクトリー (GPU の列挙係) と D3D12 デバイス (GPU を操作する窓口) を作り、機能を調べる。
    if (!m_deviceHost.Initialize()) {
        FBZZ_LOG_ERROR("DX12Context: CreateFactoryAndDevice failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [1/6] Factory/Device OK");
    // (2) 描画キュー・コマンドアロケーター・コマンドリスト・フェンスを作る。フェンスは CPU と GPU の進み具合を合わせるための目印。
    if (!m_frameSync.Initialize(m_deviceHost.GetDevice())) {
        FBZZ_LOG_ERROR("DX12Context: FrameSync initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [2/6] Queue/CommandList/Fence OK");
    // (3) スワップチェーン・バックバッファ・深度バッファを作る。表示の時に使う描画キューはここで渡す。
    if (!m_swapChain.Initialize(m_deviceHost.GetDevice(), m_deviceHost.GetFactory(), m_frameSync.GetCommandQueue(), hwnd, width, height)) {
        FBZZ_LOG_ERROR("DX12Context: SwapChain initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [3/6] SwapChain/Back Buffers/Depth Buffer OK");
    // (4) シェーダーが資源を参照するためのディスクリプターヒープを作る。
    if (!m_descriptors.Initialize(m_deviceHost.GetDevice(), m_frameSync)) {
        FBZZ_LOG_ERROR("DX12Context: DescriptorHeaps initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [4/6] Descriptor Heaps OK");
    // (5) CPU から GPU へのデータ転送 (テクスチャや頂点など) を担う仕組みを作る。
    if (!m_uploads.Initialize(m_deviceHost.GetDevice(), m_frameSync)) {
        FBZZ_LOG_ERROR("DX12Context: UploadQueue initialization failed");
        return false;
    }
    FBZZ_LOG_INFO("DX12Context: [5/6] Upload Queue OK");
    // (6) 間接描画 (描画の引数を GPU のバッファから読む方式) に使うコマンドシグネチャを作る。
    CreateCommandSignatures();
    FBZZ_LOG_INFO("DX12Context: [6/6] Command Signatures OK - Initialize complete");
    return true;
}

void DX12Context::CreateCommandSignatures()
{
    ID3D12Device* device = m_deviceHost.GetDevice();
    // 間接描画用のコマンドシグネチャを作る。
    // コマンドシグネチャは、GPU のバッファに置いた引数 (描画数など) をどう読んで実行するかを GPU に教える定義。
    // 作れなくても起動は続け、その描画経路だけを使わない。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createcommandsignature Command signature arguments and byte stride.
    // インデックス付き描画 (DrawIndexed) の引数を 1 個読むシグネチャ。1 件のサイズ (ByteStride) は引数構造体の大きさ。
    D3D12_INDIRECT_ARGUMENT_DESC indexedArgument{};
    indexedArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
    D3D12_COMMAND_SIGNATURE_DESC indexedSignature{};
    indexedSignature.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
    indexedSignature.NumArgumentDescs = 1;
    indexedSignature.pArgumentDescs = &indexedArgument;
    if (FAILED(device->CreateCommandSignature(&indexedSignature, nullptr,
                                                 IID_PPV_ARGS(&m_drawIndexedCommandSignature)))) {
        FBZZ_LOG_WARN("DX12Context: cannot create the DRAW_INDEXED command signature");
    }
    SetObjectName(m_drawIndexedCommandSignature.Get(), "DrawIndexed Signature");
    // メッシュシェーダー対応環境では、メッシュ描画 (DispatchMesh) の引数を読むシグネチャも作る。
    if (m_deviceHost.GetFeatures().SupportsMeshShaders()) {
        D3D12_INDIRECT_ARGUMENT_DESC meshArgument{};
        meshArgument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
        D3D12_COMMAND_SIGNATURE_DESC meshSignature{};
        meshSignature.ByteStride = sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
        meshSignature.NumArgumentDescs = 1;
        meshSignature.pArgumentDescs = &meshArgument;
        if (FAILED(device->CreateCommandSignature(&meshSignature, nullptr,
                                                     IID_PPV_ARGS(&m_dispatchMeshCommandSignature)))) {
            FBZZ_LOG_WARN("DX12Context: cannot create the DISPATCH_MESH command signature");
        }
        SetObjectName(m_dispatchMeshCommandSignature.Get(), "DispatchMesh Signature");
    }
}

void DX12Context::Shutdown()
{
    // DX12 の部品を終了する。GPU の作業完了を待ち、依存の浅い順に解放して、最後にデバイスとファクトリーを手放す。
    // 記録中のリストに PIX スコープを残さない。リストを手放す前に閉じる。
    m_frameSync.DiscardPixEvents();
    // 提出済みの仕事の完了を待ってから、GPU 資源を依存の浅い順 (転送 → 記述子 → バックバッファ → キュー) に手放す。
    if (m_frameSync.HasCommandQueue()) {
        m_frameSync.Flush();
    }
    m_uploads.Shutdown();
    m_descriptors.Shutdown();
    m_swapChain.Shutdown();
    m_frameSync.Shutdown();
    m_dispatchMeshCommandSignature.Reset();
    m_drawIndexedCommandSignature.Reset();

    m_deviceHost.Shutdown();
}

void DX12Context::RetireCompletedWork()
{
    // GPU が使い終わった資源を回収する。
    // 遅延解放 (使い終わるまで保留していた資源)、転送用メモリ、bindless の枠を、同じフェンスの完了値で判断する。
    // 3 つの台帳を同じ描画フェンスの完了値で回収する。遅延解放 → 転送 → bindless 枠の順。
    m_frameSync.CollectDeferredReleases();
    m_uploads.CollectCompletedUploads();
    m_descriptors.CollectCompletedFrees(m_frameSync.GetCompletedFenceValue());
}

bool DX12Context::BeginFrame()
{
    // 1 フレームを始める。前フレームが終わっているか、表示できる状態か、リサイズ要求があるかを順に確認し、
    // コマンドリストの記録を開始してバックバッファを描き込み先にする。途中で失敗したら false。
    FBZZ_PROFILE_SCOPE("DX12Frame::Begin");
    // 前のフレームの記録が終わっていない、または表示できない (最小化・隠れている) なら、このフレームは始めない。
    if (!m_frameSync.IsIdle() || !m_swapChain.CanBeginFrame()) {
        return false;
    }
    uint32_t pendingWidth = 0;
    uint32_t pendingHeight = 0;
    if (m_swapChain.TakePendingResize(pendingWidth, pendingHeight) && !ApplyResize(pendingWidth, pendingHeight)) {
        return false;
    }
    // このフレームスロットを前回使った GPU の作業が終わるまで待つ。終わる前にコマンドアロケーターを再利用すると、実行中の命令を壊す。
    if (!m_frameSync.WaitForFrameSlot()) {
        return false;
    }
    {
        FBZZ_PROFILE_SCOPE("DX12Frame::RetireResources");
        RetireCompletedWork();
    }
    // コマンドアロケーターとコマンドリストをリセットして、新しい命令を記録できる状態にする。
    if (!m_frameSync.BeginRecording()) {
        return false;
    }

    // リストが開いたので、このスロットの保持資源を手放し、コピー完了した転送先の遷移を積む。
    m_uploads.BeginFrame(m_frameSync.GetFrameIndex());
    m_swapChain.RecordFrameStart(m_frameSync.GetCommandList());
    m_frameSync.EnterGraphicsPhase();
    return true;
}

uint64_t DX12Context::EndFrame()
{
    // 1 フレームを終える。バックバッファを表示用の状態へ戻し、コマンドを GPU へ提出して画面へ Present する。
    // 戻り値は、このフレームの完了を示すフェンス値 (提出しなかったときは 0)。
    FBZZ_PROFILE_SCOPE("DX12Frame::End");
    if (!m_frameSync.IsFrameOpen()) {
        return 0;
    }
    // コンピュート用リストが閉じられていないままなら、中途半端なものは提出せず破棄する。
    if (m_frameSync.IsComputeListOpen()) {
        m_frameSync.AbortUnfinishedCompute();
        return 0;
    }
    m_swapChain.RecordFrameEnd(m_frameSync.GetCommandList());
    // 記録したコマンドリストを GPU のキューへ提出 (ExecuteCommandLists) し、完了を知らせるフェンスを予約する。
    const uint64_t fenceValue = m_frameSync.SubmitFrame();
    if (fenceValue == 0) {
        return 0;
    }
    // 画面外出力を継続する呼び手では、表示更新のないフレームも GPU 送信とフェンス更新は完了させる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/dxgi/nf-dxgi-idxgiswapchain-present Present submits the next image for display.
    if (m_swapChain.GetRenderWhenOccluded() && !m_frameSync.WasBackBufferWritten()) {
        m_frameSync.AdvanceFrame();
        return fenceValue;
    }
    // 描いた画像を画面へ送る。
    m_swapChain.Present();
    m_frameSync.AdvanceFrame();
    return fenceValue;
}

void DX12Context::Resize(uint32_t width, uint32_t height)
{
    // ウィンドウの大きさが変わったときに呼ばれる。いま作り直してよい状態なら、すぐに作り直す。
    if (!m_swapChain.RequestResize(width, height, m_frameSync.IsFrameOpen())) {
        return;
    }
    (void)ApplyResize(width, height);
}

bool DX12Context::ApplyResize(uint32_t width, uint32_t height)
{
    // スワップチェーンのバッファを新しい大きさで作り直す。
    // 作り直す前に GPU の作業をすべて待つ。バッファを使用中のまま解放できないため。
    if (!m_swapChain.IsCreated() || m_frameSync.IsFailed() || width == 0 || height == 0) {
        return false;
    }
    if (!m_frameSync.TryFlush()) {
        return false;
    }
    return m_swapChain.ResizeBuffers(width, height);
}

} // namespace fbzz::renderer
