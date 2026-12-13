/// @file    DX12ComputeRecorder.hpp
/// @brief   DirectX 12 の Compute 命令の検証・束縛・記録、Compute バッチ、非同期コンピュート、加速構造の構築。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Resources/IAccelerationStructure.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <d3d12.h>
#include <span>
#include <vector>
#include "DX12Context.hpp"
#include "DX12GpuProfiler.hpp"
#include "DX12PipelineResolver.hpp"
#include "DX12RootBindingCache.hpp"
#include "DX12RenderTargetBinder.hpp"
#include "DX12FrameDiagnostics.hpp"
#include "Commands/DX12StateTracker.hpp"
#include "Commands/DX12UploadArena.hpp"

namespace fbzz::renderer {

struct BindlessIndicesConstants;
class ResourceManager;

/// @brief Compute の Dispatch を検証してコマンドリストへ記録し、UAV バリアのバッチと非同期コンピュートの区間を管理する。DX12Renderer の部品の 1 つ。
/// @note 描画スレッド専用。参照で受け取る部品は DX12Renderer が所有し、この部品より長く生きる。
/// @note Compute バッチの状態 (書き込み資源の一覧・バッチ中か) はこの部品が持ち、フレーム開始で ResetFrame が捨てる。
class DX12ComputeRecorder final {
public:
    /// @param[in] context デバイス・フレーム同期・コマンドリストの所有元。
    /// @param[in] uploadArena 定数・添字を置くフレーム別の転送領域。
    /// @param[in] pipelines Compute の PSO とルートシグネチャのキャッシュ。
    /// @param[in] stateTracker 資源遷移の追跡表。
    /// @param[in] rootBindings ルート引数の重複設定を弾く記憶。
    /// @param[in] targets 記録先リストの選択と、非同期区間から戻る際の描画先の張り直し。
    /// @param[in] gpuProfiler PIX のイベント名に使う計測中のビュー名の取得元。
    /// @param[in] diagnostics 記録・準備失敗の件数を数える先。
    DX12ComputeRecorder(DX12Context& context, DX12UploadArena& uploadArena, DX12PipelineResolver& pipelines,
        DX12StateTracker& stateTracker, DX12RootBindingCache& rootBindings, DX12RenderTargetBinder& targets,
        DX12GpuProfiler& gpuProfiler, DX12FrameDiagnostics& diagnostics);

    /// @brief フレーム開始で、前フレームの Compute バッチの状態を捨てる。
    void ResetFrame();
    /// @brief Dispatch を 1 回記録する。
    /// @return 記録できたとき true。検証・準備に失敗したときは GPU の状態を変えずに false。
    [[nodiscard]] bool TryDispatch(const ComputeCall& call, ResourceManager& resources);
    /// @brief 加速構造を描画リストへ 1 回だけ構築する。非同期区間・バッチ中は拒否する。
    [[nodiscard]] bool BuildAccelerationStructure(ResourceHandle<AccelerationStructureTag> handle, ResourceManager& resources);
    /// @brief 独立した Dispatch 群の UAV バリアをまとめるバッチを始める。
    void BeginComputeBatch();
    /// @brief バッチを終え、溜めた書き込み資源へ UAV バリアを記録する。
    void EndComputeBatch();
    /// @brief 非同期コンピュートの区間を始める。ここまでの描画を投入し、コンピュートキューがその完了を待ってから以降を記録する。使えなければ false。
    /// @pre 区間へ渡す資源は、描画グラフの計画のバリアがコンピュートキューの扱える使い方へ切り替えてあること (QUEUE_BEGIN の前の並び)。
    [[nodiscard]] bool BeginAsyncCompute();
    /// @brief 非同期コンピュートの区間を終え、コンピュートキューへ投入してフェンスを進める。描画キューはまだ待たない。
    void EndAsyncCompute();
    /// @brief 描画キューに、投入済みの非同期コンピュートの完了を待たせる。ここまでの描画は先に投入し、区間と重ねて走らせる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/user-mode-heap-synchronization Multi-engine synchronization
    void WaitForAsyncCompute();

private:
    /// @brief TLAS と raw SRV のキュー・スロット・資源の契約を検証する。
    [[nodiscard]] bool ValidateComputeSpecialReads(const ComputeCall& call, ResourceManager& resources) const;
    /// @brief raw SRV が書き込みと競合せず、描画キューの Compute から読めるか検証する。
    /// @param[in] handle raw SRV として使う頂点バッファ。
    /// @param[in] vertexOutput 同じ Dispatch が直接 UAV に束縛する頂点バッファ。未指定なら無効ハンドル。
    /// @param[in,out] resources ハンドル解決と SRV 添字取得に使う管理元。
    /// @return この Dispatch から安全に参照できるとき true。
    [[nodiscard]] bool ValidateComputeRawRead(ResourceHandle<BufferTag> handle,
        ResourceHandle<BufferTag> vertexOutput, ResourceManager& resources) const;
    [[nodiscard]] bool ValidateComputeRayBindings(const ComputeCall& call, ResourceManager& resources) const;
    [[nodiscard]] bool ValidateComputeIndirectResources(const ComputeCall& call, ResourceManager& resources) const;
    [[nodiscard]] bool ValidateComputeDescriptors(const ComputeCall& call, ResourceManager& resources) const;
    [[nodiscard]] bool PrepareComputeConstants(const ComputeCall& call, ResourceManager& resources,
                                                std::span<D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses) const;
    /// @brief Compute 用のディスクリプタヒープ、ルートシグネチャ、PSO、定数を順に束縛する。
    /// @param[in,out] commands Dispatch を記録するコマンドリスト。
    /// @param[in] pipeline 使用する Compute シェーダーに対応する PSO。
    /// @param[in] constantAddresses ルートスロット順の定数バッファ GPU アドレス。未指定スロットも既定値を持つ。
    void BindComputePipeline(ID3D12GraphicsCommandList& commands, ID3D12PipelineState& pipeline,
        std::span<const D3D12_GPU_VIRTUAL_ADDRESS> constantAddresses);
    void QueueComputeReads(const ComputeCall& call, ResourceManager& resources);
    [[nodiscard]] std::vector<ID3D12Resource*> QueueComputeWrites(const ComputeCall& call, ResourceManager& resources);
    [[nodiscard]] static BindlessIndicesConstants CollectComputeIndices(const ComputeCall& call, ResourceManager& resources);
    void SynchronizeComputeWrites(ID3D12GraphicsCommandList& commands, std::span<ID3D12Resource* const> writtenResources);

    DX12Context& m_context; ///< デバイス・フレーム同期・コマンドリストの所有元 (DX12Renderer が所有)。
    DX12UploadArena& m_uploadArena; ///< 定数・添字を置く転送領域 (DX12Renderer が所有)。
    DX12PipelineResolver& m_pipelines; ///< Compute の PSO とルートシグネチャのキャッシュ (DX12Renderer が所有)。
    DX12StateTracker& m_stateTracker; ///< 資源遷移の追跡表 (DX12Renderer が所有)。
    DX12RootBindingCache& m_rootBindings; ///< ルート引数の重複設定を弾く記憶 (DX12Renderer が所有)。
    DX12RenderTargetBinder& m_targets; ///< 記録先リストの選択と描画先の張り直し (DX12Renderer が所有)。
    DX12GpuProfiler& m_gpuProfiler; ///< PIX のイベント名に使うビュー名の取得元 (DX12Renderer が所有)。
    DX12FrameDiagnostics& m_diagnostics; ///< 記録・準備失敗の件数の数え先 (DX12Renderer が所有)。
    std::vector<ID3D12Resource*> m_computeBatchWrittenResources; ///< 独立 Dispatch 群が書いた UAV。バッチ末尾のバリアへまとめる。
    bool m_computeBatchActive = false; ///< UAV バリアをまとめる Compute バッチの記録中か。
};

} // namespace fbzz::renderer
