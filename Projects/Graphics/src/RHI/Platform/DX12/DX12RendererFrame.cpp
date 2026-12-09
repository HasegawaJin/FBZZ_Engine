/// @file    DX12RendererFrame.cpp
/// @brief   DirectX 12 の描画器のフレーム開始・終了、画面寸法・垂直同期の設定、フレーム診断 (IRenderFrameControl)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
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
#include <Graphics/RHI/Resources/BindlessIndices.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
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
constexpr uint32_t CONSTANT_BUFFER_REGISTER_BYTES = 4 * sizeof(uint32_t);

} // namespace

void DX12Renderer::ConfigureBindingDiagnostics()
{
    // 環境変数から、リソース束縛 (シェーダーへ渡す資源の設定) の診断オプションを読む。
    // 開発中に性能や挙動を調べるためのスイッチで、通常は何も設定しなくてよい。
    // 既定では束縛の走査をまとめる最適化 (fusion) を有効、診断出力を無効にする。
    m_bindingFusionEnabled = true;
    m_bindingDiagnostics = false;
    if (const char* mode = std::getenv("FBZZ_DX12_BINDING_SCAN_FUSION")) {
        m_bindingFusionEnabled = std::strcmp(mode, "1") == 0;
    }
    if (const char* diagnostic = std::getenv("FBZZ_DX12_BINDLESS_INDICES_DIAGNOSTICS")) {
        m_bindingDiagnostics = std::strcmp(diagnostic, "1") == 0;
    }
    if (std::getenv("FBZZ_DX12_BINDING_SCAN_FUSION") || m_bindingDiagnostics) {
        std::fprintf(stderr, "DX12_BINDING_SCAN_CONFIG fused=%u diagnostic=%u\n",
            static_cast<unsigned>(m_bindingFusionEnabled), static_cast<unsigned>(m_bindingDiagnostics));
    }
}

void DX12Renderer::BeginFrame()
{
    // 1 フレームの描画の開始。毎フレームの最初に呼ばれる。
    // コマンドリスト (GPU への命令を書き溜める帳面) を使える状態にし、前フレームの状態を引き継がないよう記録状態を初期化する。
    // コンテキスト側でフレームを開始できなかった (デバイス喪失やスワップチェーンの再作成中など) ときは、このフレームは描かない。
    if (!m_context.BeginFrame()) {
        return;
    }

    // 診断用のカウンターを 0 に戻す。
    ResetFrameDiagnostics();
    BeginPreparedSkinningFrame(m_preparedSkinningPool);
    // GPU 計測のためフレームの測定領域を開く。
    m_gpuProfiler.BeginFrame();

    // Context が新しいリストに設定したバックバッファを、描画先の記憶にも反映する。
    // リストの Reset で前フレームの束縛は消えるので、ルート引数の記憶も捨てる。
    m_computeBatchActive = false;
    m_computeBatchWrittenResources.clear();
    m_recording.ResetForFrame(m_context.GetSwapChain().GetWidth(), m_context.GetSwapChain().GetHeight());

    // 共通の定数も新しい転送スロットに用意する。
    // このフレーム用のアップロード領域の使い始めを宣言する。
    // GPU がこの領域の前回の内容を読み終えていることはフレーム同期が保証している。
    m_uploadArena.BeginFrame(m_gpuProfiler.GetFrameSlot());
    // 資源が指定されなかったときに読ませる既定の定数を用意する。
    PrepareFrameDefaultBindings();
}

void DX12Renderer::ResetFrameDiagnostics()
{
    // フレームごとの診断カウンター (描画数・転送数・失敗数など) をすべて 0 に戻す。
    m_bindingDraws = 0;
    m_bindingUploads = 0;
    m_emptyBindingReuses = 0;
    m_bindingFailures = 0;
    m_rejectedDrawPreparations = 0;
    m_rejectedDispatchPreparations = 0;
    m_recordedDraws = 0;
    m_recordedDispatches = 0;
    m_bindingResourceOwner = 0;
    m_bindingResourceFrame = 0;
    m_bindingResourceCoherent = true;
    m_bindingSectionMs = 0;
}

void DX12Renderer::PrepareFrameDefaultBindings()
{
    // シェーダーが「何も指定されていない」資源を読んでも安全なように、既定の定数バッファを 2 つ作る。
    // どちらも、フレームごとのアップロード領域に置いたデータへの GPU アドレスで指す。
    // Root CBV はサイズを持たない。未指定の CBV でも読み得る最大 64 KiB をゼロで埋める。
    /// @see https://microsoft.github.io/DirectX-Specs/d3d/ResourceBinding.html#using-descriptors-directly-in-the-root-arguments Using descriptors directly in the root arguments
    D3D12_GPU_VIRTUAL_ADDRESS nullConstantAddress = 0;
    // アップロード領域から、全部 0 の定数バッファ用のメモリを確保する。
    // 確保サイズ (最大 4096 要素 × 16 バイト = 64 KiB) と配置の揃え (256 バイト) は D3D12 の定数バッファの規格値。
    const auto nullConstant = m_uploadArena.Allocate(
        D3D12_REQ_CONSTANT_BUFFER_ELEMENT_COUNT * CONSTANT_BUFFER_REGISTER_BYTES,
        D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (nullConstant) {
        std::memset(nullConstant.cpu, 0, nullConstant.size);
        nullConstantAddress = nullConstant.gpu;
    }

    // 参照資源を持たない描画どうしで、全添字が無効な読み取り専用の b14 を共有する。
    D3D12_GPU_VIRTUAL_ADDRESS invalidBindlessAddress = 0;
    // 全ての bindless 添字を「無効」にした定数バッファ (b14) を 1 つ作る。
    const auto invalidIndices = m_uploadArena.Allocate(
        sizeof(BindlessIndicesConstants), D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);
    if (invalidIndices) {
        BindlessIndicesConstants blank;
        blank.Reset();
        std::memcpy(invalidIndices.cpu, &blank, sizeof(blank));
        invalidBindlessAddress = invalidIndices.gpu;
    }
    // 作った 2 つの GPU アドレスを記録状態へ登録する。以降の描画で未指定の資源の代わりに使われる。
    m_recording.SetFrameDefaultAddresses(nullConstantAddress, invalidBindlessAddress);
}

void DX12Renderer::EndFrame()
{
    // 1 フレームの描画の終了。コマンドリストを閉じ、GPU へ提出 (Submit) し、画面へ表示 (Present) する。
    // 呼び出し側が閉じ忘れても、UAV 書き込みを未同期のまま Submit しない。
    // 呼び出し側が閉じ忘れても、UAV 書き込みを未同期のまま Submit しない。
    EndComputeBatch();

    // コマンドリストを閉じる前に、タイムスタンプの Resolve と PIX イベントの終了を記録する。
    // コマンドリストを閉じる前に、タイムスタンプの Resolve と PIX イベントの終了を記録する。
    // Resolve は GPU 上の計測値を CPU から読める場所へ書き出す命令。
    m_gpuProfiler.EndFrameRecording();
    const uint32_t frameIndex = m_gpuProfiler.GetFrameSlot();

    // 最終提出のフェンスを、変形済み頂点の再利用とクエリの読み戻しの基準にする。
    // コマンドリストを閉じて GPU へ提出し、表示する。
    // 戻り値のフェンス値は「この値まで GPU が進めばこのフレームは完了」という目印。
    const uint64_t submittedFence = m_context.EndFrame();
    // 提出のフェンスを、変形済み頂点の再利用とクエリの読み戻しの基準にする。
    EndPreparedSkinningFrame(m_preparedSkinningPool, submittedFence);
    m_gpuProfiler.OnFrameSubmitted(submittedFence);
    ReportFrameDiagnostics(frameIndex);
}

void DX12Renderer::ReportFrameDiagnostics(uint32_t frameIndex)
{
    // フレーム終了時に診断情報を出す。アップロード領域の不足などの失敗があれば警告し、診断モードなら束縛の統計を 1 行の JSON で出す。
    const auto usage = m_uploadArena.GetFrameUsage(frameIndex);
    // アップロード領域が足りず確保に失敗した、または描画・ディスパッチの準備を断ったフレームでは、原因調査のために数値を警告に出す。
    const bool hasPreparationFailures = usage.failedAllocations != 0
        || m_rejectedDrawPreparations != 0 || m_rejectedDispatchPreparations != 0;
    if (hasPreparationFailures) {
        FBZZ_LOG_WARN("DX12 Upload: recordedDraws=%llu recordedDispatches=%llu rejectedDraws=%llu "
                      "rejectedDispatches=%llu failedAllocations=%zu "
                      "failedRequestBytes=%zu largestFailedRequestBytes=%zu usedBytes=%zu committedBytes=%zu",
                      static_cast<unsigned long long>(m_recordedDraws), static_cast<unsigned long long>(m_recordedDispatches),
                      static_cast<unsigned long long>(m_rejectedDrawPreparations),
                      static_cast<unsigned long long>(m_rejectedDispatchPreparations), usage.failedAllocations,
                      usage.failedRequestBytes, usage.largestFailedRequestBytes, usage.usedBytes, usage.committedBytes);
    }
    // 診断モードでなければここまで。
    if (!m_bindingDiagnostics) {
        return;
    }

    // 計測ツールが追跡するフレーム番号と、束縛の訪問・再利用・転送量を一行に出す。
    std::fprintf(stderr, "DX12_BINDING_SCAN_JSON {\"frame\":%llu,\"resourceOwner\":%llu,"
        "\"observedResourceFrame\":%llu,\"resourceCoherent\":%s,\"fused\":%s,\"visits\":%llu,"
        "\"uploads\":%llu,\"emptyReuses\":%llu,\"failures\":%llu,\"bindingSectionMs\":%.9f,"
        "\"uploadPagesUsed\":%zu,\"uploadResidentPages\":%zu,\"uploadUsedBytes\":%zu,"
        "\"uploadCommittedBytes\":%zu,\"failedAllocations\":%zu,\"failedRequestBytes\":%zu,"
        "\"recordedDraws\":%llu,\"recordedDispatches\":%llu,\"rejectedDraws\":%llu,\"rejectedDispatches\":%llu}\n",
        static_cast<unsigned long long>(m_gpuProfiler.GetPhysicalFrameSerial()), static_cast<unsigned long long>(m_bindingResourceOwner),
        static_cast<unsigned long long>(m_bindingResourceFrame), m_bindingResourceCoherent ? "true" : "false",
        m_bindingFusionEnabled ? "true" : "false", static_cast<unsigned long long>(m_bindingDraws),
        static_cast<unsigned long long>(m_bindingUploads), static_cast<unsigned long long>(m_emptyBindingReuses),
        static_cast<unsigned long long>(m_bindingFailures), m_bindingSectionMs, usage.pagesUsed, usage.residentPages,
        usage.usedBytes, usage.committedBytes, usage.failedAllocations, usage.failedRequestBytes,
        static_cast<unsigned long long>(m_recordedDraws), static_cast<unsigned long long>(m_recordedDispatches),
        static_cast<unsigned long long>(m_rejectedDrawPreparations),
        static_cast<unsigned long long>(m_rejectedDispatchPreparations));
}

void DX12Renderer::Resize(uint32_t width, uint32_t height)
{
    // ウィンドウの大きさが変わったとき、スワップチェーンのバッファを新しい大きさに作り直す。
    m_context.Resize(width, height);
}

void DX12Renderer::SetVSync(bool enabled)
{
    // 垂直同期 (VSync) の有無を設定する。有効だと画面の更新に合わせて表示し、ティアリングを防ぐ。
    m_context.GetSwapChain().SetVSync(enabled);
}

bool DX12Renderer::GetVSync() const
{
    // 現在の垂直同期の設定を返す。
    return m_context.GetSwapChain().GetVSync();
}

} // namespace fbzz::renderer
