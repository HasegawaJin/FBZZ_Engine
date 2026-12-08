/// @file    DX12DescriptorHeaps.hpp
/// @brief   DirectX 12 の SRV 記述子ヒープ (ImGui・永続 bindless) と CPU 専用の記述子ページ、枠の確保。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>

#include <cstdint>
#include <d3d12.h>
#include <vector>
#include <wrl/client.h>
#include "DX12BindlessSlotAllocator.hpp"

namespace fbzz::renderer {

class DX12FrameSync;

/// @brief シェーダーから見える記述子の置き場と、その枠の確保。DX12Context の部品の 1 つ。
/// @note 持つもの: ImGui 用 SRV ヒープ、永続 bindless レンジ (リソース SRV ヒープ)、CPU 専用の記述子ページ。
/// @note RTV/DSV ヒープは持たない (DX12SwapChain)。
/// @note bindless 枠の返却は、フレームの記録段階に応じた寿命規則 (DX12FrameSync::GetRetirementFenceValue) に従うため
/// @note       FrameSync を借用する。完了した返却の回収は DX12Context が BeginFrame で CollectCompletedFrees を呼ぶ。
/// @note 描画スレッド専用。
class DX12DescriptorHeaps final {
public:
    /// @brief 無効な枠を表す値。ITexture などの RHI 側の無効値と一致していること。
    static constexpr uint32_t INVALID_BINDLESS_INDEX = DX12BindlessSlotAllocator::INVALID_INDEX;
    static constexpr uint32_t IMGUI_DESCRIPTOR_CAPACITY = 4096;  ///< ImGui 用 SRV ヒープの枠数。
    /// @note 永続 bindless レンジの枠数。1 テクスチャ = 1 枠で、シーン中の全テクスチャが同時に載る想定。
    /// @note 16384 の根拠: Stage_02 (最大シーン) の実測でテクスチャは 3 桁に収まる。Editor の
    /// @note       プレビューとフォントアトラスを足しても 1 桁余る規模を取り、枯渇時はテーブル経路へ縮退する。
    static constexpr uint32_t BINDLESS_DESCRIPTOR_CAPACITY = 16384;

    /// @brief SRV ヒープを作り、bindless の台帳を初期化する。
    /// @param[in] device 作成に使うデバイス。借用し、Shutdown まで生存していること。
    /// @param[in] frameSync 枠の返却の寿命規則に使う同期。借用し、Shutdown まで生存していること。
    FBZZ_GRAPHICS_API bool Initialize(ID3D12Device* device, DX12FrameSync& frameSync);
    /// @brief ヒープと台帳を解放する。冪等。
    /// @pre GPU がヒープを使い終えていること (DX12Context が Flush 済み)。
    FBZZ_GRAPHICS_API void Shutdown();
    /// @brief 完了したフェンスを通過した bindless 枠の返却を、再利用できるようにする。
    /// @param[in] completedFenceValue 描画フェンスの完了値。
    FBZZ_GRAPHICS_API void CollectCompletedFrees(uint64_t completedFenceValue);

    [[nodiscard]] ID3D12DescriptorHeap* GetImGuiSrvHeap() const { return m_imguiSrvHeap.Get(); }
    [[nodiscard]] ID3D12DescriptorHeap* GetResourceSrvHeap() const { return m_resourceSrvHeap.Get(); }
    [[nodiscard]] uint32_t GetSrvDescriptorIncrement() const { return m_srvIncrement; }

    /// @name ImGui の記述子
    /// @{
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetImGuiSrvCpu() const;
    FBZZ_GRAPHICS_API D3D12_GPU_DESCRIPTOR_HANDLE GetImGuiSrvGpu() const;
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetImGuiSrvCpu(uint32_t index) const;
    FBZZ_GRAPHICS_API D3D12_GPU_DESCRIPTOR_HANDLE GetImGuiSrvGpu(uint32_t index) const;
    [[nodiscard]] uint32_t GetImGuiDescriptorCapacity() const { return IMGUI_DESCRIPTOR_CAPACITY; }
    /// @}

    /// @name 永続 bindless ディスクリプタ
    /// @{
    /// @note 動的リングと分ける理由: 動的リングはフレームごとに巻き戻る前提で、同じ添字が翌フレーム
    /// @note       には別のリソースを指す。bindless の添字はテクスチャの «識別子» としてシーンやマテリアル
    /// @note       側に載るため、リソースが生きている限り不変でなければならない。

    /// @brief 永続レンジから 1 枠確保する。返るのはヒープ先頭からの添字 (シェーダーが使う値)。
    /// @return 枯渇した場合は INVALID_BINDLESS_INDEX。呼び出し側はテーブル経路へ縮退すること。
    FBZZ_GRAPHICS_API uint32_t AllocateBindlessSlot();

    /// @brief 枠を解放する。GPU が参照し終えるまで再利用しない。
    /// @note 現在記録中のコマンドリストがまだその添字を読む可能性があるため、フェンス通過まで
    /// @note       フリーリストへ戻さない。即時に戻すと、直後の確保が生きている描画のテクスチャを奪う。
    FBZZ_GRAPHICS_API void FreeBindlessSlot(uint32_t index);

    /// @brief 永続レンジ内の CPU ハンドル。ここへ SRV を書き込むと添字で引けるようになる。
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetBindlessCpu(uint32_t index) const;

    /// @brief 任意の CPU ディスクリプタを新しい枠へ複製し、その添字を返す。
    /// @return 枯渇していれば INVALID_BINDLESS_INDEX。
    /// @note リソース自身が添字を持てない一時ビュー (IBL ベイクの面ごと UAV など) 用。
    /// @note       呼び出し側が使い終わったら FreeBindlessSlot で返すこと。
    FBZZ_GRAPHICS_API uint32_t PublishBindlessDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE source);

    [[nodiscard]] uint32_t GetBindlessCapacity() const { return BINDLESS_DESCRIPTOR_CAPACITY; }
    [[nodiscard]] uint32_t GetBindlessUsage() const { return m_bindless.GetUsage(); }
    /// @}

    /// @name CPU 専用の記述子
    /// @{
    /// @note 描画スレッド専用。CPU staging は共有ページへ置き、buffer ごとの native heap 生成を避ける。
    /// @return 失敗時は INVALID_BINDLESS_INDEX。GPU の bindless 添字とは別の索引。
    /// @see Docs/design/dx12-resource-descriptors.md
    FBZZ_GRAPHICS_API uint32_t AllocateCpuResourceDescriptor();
    /// @note CPU staging は CopyDescriptorsSimple 完了後 GPU から参照されず、即時に再利用できる。
    /// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-copydescriptorssimple Immediate descriptor copy.
    FBZZ_GRAPHICS_API void FreeCpuResourceDescriptor(uint32_t index);
    FBZZ_GRAPHICS_API D3D12_CPU_DESCRIPTOR_HANDLE GetCpuResourceDescriptor(uint32_t index) const;
    /// @}

private:
    static constexpr uint32_t CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE = 4096;  ///< CPU 側リソース記述子の 1 ページあたりの枠数。
    /// @note m_resourceSrvHeap は永続 bindless レンジだけを持つ。
    /// @note ヒープ先頭は永続 bindless 枠で、null ディスクリプタやフレームごとの動的リングは置かない。
    /// @note 添字がそのままヒープ先頭からの位置になるので、base は 0。
    static constexpr uint32_t BINDLESS_HEAP_BASE = 0;

    ID3D12Device* m_device = nullptr; ///< 借用したデバイス。所有は DX12Context。
    DX12FrameSync* m_frameSync = nullptr; ///< 枠の返却の寿命規則に使う同期。所有は DX12Context。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_imguiSrvHeap; ///< ImGui 用の shader-visible SRV ヒープ。
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_resourceSrvHeap; ///< 永続 bindless レンジ。
    uint32_t m_srvIncrement = 0; ///< CBV/SRV/UAV の記述子の間隔 [byte]。
    DX12BindlessSlotAllocator m_bindless; ///< 永続 bindless の枠の台帳。
    std::vector<Microsoft::WRL::ComPtr<ID3D12DescriptorHeap>> m_cpuResourceDescriptorPages; ///< CPU 専用の記述子ページ。
    std::vector<uint32_t> m_cpuResourceDescriptorFreeList; ///< 再利用できる CPU 記述子の添字。
    uint32_t m_cpuResourceDescriptorNext = 0; ///< 未使用の先頭の CPU 記述子の添字。
};

} // namespace fbzz::renderer
