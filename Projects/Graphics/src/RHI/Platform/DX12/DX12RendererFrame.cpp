/// @file    DX12RendererFrame.cpp
/// @brief   DirectX 12 の描画器のフレーム開始・終了、画面寸法・垂直同期の設定(IRenderFrameControl)。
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

void DX12Renderer::BeginFrame()
{
    // 1 フレームの描画の開始。毎フレームの最初に呼ばれる。
    // コマンドリスト (GPU への命令を書き溜める帳面) を使える状態にし、前フレームの状態を引き継がないよう記録状態を初期化する。
    // コンテキスト側でフレームを開始できなかった (デバイス喪失やスワップチェーンの再作成中など) ときは、このフレームは描かない。
    if (!m_context.BeginFrame()) {
        return;
    }

    // 診断用のカウンターとバリアの数を 0 に戻す。
    m_diagnostics.ResetFrame();
    m_stateTracker.ResetFrameStats();
    BeginPreparedSkinningFrame(m_preparedSkinningPool);
    // GPU 計測のためフレームの測定領域を開く。
    m_gpuProfiler.BeginFrame();

    // Context が新しいリストに設定したバックバッファを、描画先の記憶にも反映する。
    // リストの Reset で前フレームの束縛は消えるので、ルート引数の記憶も捨てる。
    m_compute.ResetFrame();
    m_targetState.ResetForFrame(m_context.GetSwapChain().GetWidth(), m_context.GetSwapChain().GetHeight());
    m_rootBindings.Invalidate();

    // 共通の定数も新しい転送スロットに用意する。
    // このフレーム用のアップロード領域の使い始めを宣言する。
    // GPU がこの領域の前回の内容を読み終えていることはフレーム同期が保証している。
    m_uploadArena.BeginFrame(m_gpuProfiler.GetFrameSlot());
    // 資源が指定されなかったときに読ませる既定の定数を用意する。
    PrepareFrameDefaultBindings();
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
    m_rootBindings.SetFrameDefaultAddresses(nullConstantAddress, invalidBindlessAddress);
}

void DX12Renderer::EndFrame()
{
    // 1 フレームの描画の終了。コマンドリストを閉じ、GPU へ提出 (Submit) し、画面へ表示 (Present) する。
    // 呼び出し側が閉じ忘れても、UAV 書き込みを未同期のまま Submit しない。
    // 呼び出し側が閉じ忘れても、UAV 書き込みを未同期のまま Submit しない。
    m_compute.EndComputeBatch();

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
    m_gpuProfiler.OnFrameSubmitted(submittedFence, m_stateTracker.GetFrameStats());
    m_diagnostics.Report(m_uploadArena, frameIndex, m_gpuProfiler.GetPhysicalFrameSerial());
    m_diagnostics.ReportBarriers(m_stateTracker.GetFrameStats(), m_gpuProfiler.GetPhysicalFrameSerial());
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
