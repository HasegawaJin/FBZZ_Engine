/// @file    DX12RootBindingCache.hpp
/// @brief   描画リストへ最後に束縛したルート引数 (CBV・ルートシグネチャ・PSO・SRV ヒープ) の記憶と、フレーム共通の既定の束縛アドレス。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <array>
#include <cstdint>
#include <d3d12.h>

namespace fbzz::renderer {

/// @brief 「いま描画リストへ何を束縛したか」のうち、ルート引数の重複設定を弾くための記憶。DX12Renderer の部品の 1 つ。
/// @note 持つもの:
/// @note       ルート引数の重複設定を弾く記憶 (CBV アドレス・ルートシグネチャ・PSO・SRV ヒープ・外部記録の世代)。
/// @note       フレーム共通の既定の束縛 (ゼロ埋め定数・全添字無効の b14) の GPU アドレス。
/// @note 記憶は実際のリストへは触れない。リストへ積むのは DX12DrawRecorder / DX12ComputeRecorder で、ここは「積んだ」「積み直しが要る」を答える。
/// @note 束縛中の描画先とビューポートは DX12RenderTargetState が持つ。
/// @note 描画スレッド専用。
class DX12RootBindingCache final {
public:
    /// @name ルート引数の記憶
    /// @{
    /// @brief 記憶をすべて捨てる。コマンドリストの Reset・Compute との切り替え・ルートシグネチャの再設定のたびに呼ぶ。
    /// @note ルートシグネチャの再設定は全ルート引数を無効化するため、直前値も nullptr へ戻す。
    void Invalidate()
    {
        m_lastRootCbv.fill(0);
        m_rootCbvCacheValid = false;
        m_lastGraphicsRootSignature = nullptr;
        m_lastPipelineState = nullptr;
        m_lastDescriptorHeap = nullptr;
    }
    /// @brief 共有コマンドリストへ外部 (ImGui / IblBaker) が記録していたら記憶を捨てる。
    /// @param[in] generation DX12FrameSync::GetPipelineStateGeneration の現在値。
    /// @return 記憶を捨てたら true。
    bool SyncExternalPipelineGeneration(uint64_t generation)
    {
        if (m_seenPipelineStateGeneration == generation) {
            return false;
        }
        Invalidate();
        m_seenPipelineStateGeneration = generation;
        return true;
    }
    /// @brief 描画のルート CBV を設定し直す必要があるか。
    /// @param[in] slot ルートスロット。
    /// @param[in] address 束縛したい CBV の GPU アドレス。
    [[nodiscard]] bool NeedsRootCbv(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS address) const
    {
        return !m_rootCbvCacheValid || m_lastRootCbv[slot] != address;
    }
    /// @brief スロットへ CBV を設定したことを記憶する。
    void NoteRootCbv(uint32_t slot, D3D12_GPU_VIRTUAL_ADDRESS address) { m_lastRootCbv[slot] = address; }
    /// @brief 全スロットの CBV を確認し終えたので、以後は差分だけを設定してよい。
    void NoteRootCbvsComplete() { m_rootCbvCacheValid = true; }
    [[nodiscard]] bool NeedsGraphicsRootSignature(ID3D12RootSignature* signature) const { return m_lastGraphicsRootSignature != signature; }
    void NoteGraphicsRootSignature(ID3D12RootSignature* signature) { m_lastGraphicsRootSignature = signature; }
    [[nodiscard]] bool NeedsDescriptorHeap(ID3D12DescriptorHeap* heap) const { return m_lastDescriptorHeap != heap; }
    void NoteDescriptorHeap(ID3D12DescriptorHeap* heap) { m_lastDescriptorHeap = heap; }
    [[nodiscard]] bool NeedsPipelineState(ID3D12PipelineState* pipeline) const { return m_lastPipelineState != pipeline; }
    void NotePipelineState(ID3D12PipelineState* pipeline) { m_lastPipelineState = pipeline; }
    /// @}


    /// @name フレーム共通の既定の束縛
    /// @{
    /// @brief 当該フレームの転送領域に用意した既定の束縛の GPU アドレスを記憶する。確保に失敗したものは 0。
    /// @param[in] nullConstantAddress 未指定の定数スロットへ束縛するゼロ埋め領域。
    /// @param[in] invalidBindlessAddress 全スロット未使用の Draw が共有する b14。
    void SetFrameDefaultAddresses(D3D12_GPU_VIRTUAL_ADDRESS nullConstantAddress,
                                  D3D12_GPU_VIRTUAL_ADDRESS invalidBindlessAddress)
    {
        m_nullConstantAddress = nullConstantAddress;
        m_invalidBindlessAddress = invalidBindlessAddress;
    }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS GetNullConstantAddress() const { return m_nullConstantAddress; }
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS GetInvalidBindlessAddress() const { return m_invalidBindlessAddress; }
    /// @}

private:
    D3D12_GPU_VIRTUAL_ADDRESS m_nullConstantAddress = 0; ///< 未指定の定数スロットへ束縛するゼロ埋め領域の GPU アドレス。確保失敗時は 0。
    D3D12_GPU_VIRTUAL_ADDRESS m_invalidBindlessAddress = 0; ///< このフレーム内の全スロット未使用の Draw が共有する b14 の GPU アドレス。
    std::array<D3D12_GPU_VIRTUAL_ADDRESS, bindingCount::CONSTANT_BUFFERS> m_lastRootCbv{}; ///< 描画のルートスロットごとに直前の CBV アドレスを保持する。
    bool m_rootCbvCacheValid = false; ///< 現在のリストとルートシグネチャで、記憶した CBV の束縛を再利用できるか。
    ID3D12RootSignature* m_lastGraphicsRootSignature = nullptr; ///< 描画リストに束縛したシグネチャの借用参照。再設定時は全 CBV を束縛し直す。
    ID3D12PipelineState* m_lastPipelineState = nullptr; ///< 描画リストに最後に束縛した PSO の借用参照。
    ID3D12DescriptorHeap* m_lastDescriptorHeap = nullptr; ///< 描画リストに最後に束縛した SRV ヒープの借用参照。
    uint64_t m_seenPipelineStateGeneration = 0; ///< 外部から描画リストへの記録を検出する、最後に確認した FrameSync の世代。
};

} // namespace fbzz::renderer
