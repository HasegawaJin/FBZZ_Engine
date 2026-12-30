/// @file    DX12DescriptorHeaps.cpp
/// @brief   DirectX 12 の SRV 記述子ヒープの作成と、ImGui・CPU 資源・bindless の記述子の確保。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12DescriptorHeaps.hpp"
#include "DX12CheckResult.hpp"
#include "DX12ObjectNaming.hpp"
#include "DX12FrameSync.hpp"
#include <Core/Logger/Logger.hpp>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

bool DX12DescriptorHeaps::Initialize(ID3D12Device* device, DX12FrameSync& frameSync)
{
    // 起動時に 1 回呼ばれ、シェーダーから見えるディスクリプターヒープを 2 つ作る。
    // ディスクリプター (記述子) とは「このテクスチャ/バッファをこう読む」という GPU 向けの小さな説明書で、
    // ディスクリプターヒープはそれを並べて置いておく GPU 用の配列。シェーダーは配列内の番号で資源を指す。
    // ひとつは ImGui (エディター UI) 用、もうひとつは通常の描画資源 (bindless) 用。
    m_device = device;
    m_frameSync = &frameSync;
    // bindless の枠の台帳を空の状態で用意する。
    m_bindless.Reset(BINDLESS_DESCRIPTOR_CAPACITY);

    // ヒープの設定。CBV_SRV_UAV は「定数バッファ・読み取りテクスチャ・読み書きテクスチャ」を同じヒープに混在できる種類。
    // SHADER_VISIBLE は GPU のシェーダーから直接参照できる印で、これが無いと CPU がコピー元にするだけの置き場になる。
    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = IMGUI_DESCRIPTOR_CAPACITY;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_imguiSrvHeap)), "Create ImGui SRV heap")) {
        return false;
    }
    SetObjectName(m_imguiSrvHeap.Get(), "ImGui Descriptors");

    // bindless 一本になったので、このヒープは永続レンジそのもの。
    // 添字はヒープ先頭からの位置 (`BINDLESS_HEAP_BASE` = 0)。
    srvDesc.NumDescriptors = BINDLESS_HEAP_BASE + BINDLESS_DESCRIPTOR_CAPACITY;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_resourceSrvHeap)), "Create resource SRV heap")) {
        return false;
    }
    SetObjectName(m_resourceSrvHeap.Get(), "Bindless Descriptors");

    // bindless では «束縛されていない» を添字 `INVALID_BINDLESS_INDEX` で表すため、
    // null ビューは要らない。

    // ヒープ内でディスクリプター 1 つ分が何バイトかを GPU/ドライバーに尋ねて覚える。
    // このサイズは GPU ごとに異なるので固定値にせず、「先頭ハンドル + 添字 × この値」で位置を計算するのに使う。
    m_srvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}

void DX12DescriptorHeaps::Shutdown()
{
    // 終了処理。ヒープと確保の台帳をすべて手放す。
    m_imguiSrvHeap.Reset();
    m_resourceSrvHeap.Reset();
    m_cpuResourceDescriptorPages.clear();
    m_cpuResourceDescriptorFreeList.clear();
    m_cpuResourceDescriptorNext = 0;
    // 永続 bindless の台帳もヒープと一緒に捨てる (DX12BindlessSlotAllocator::Reset の理由を参照)。
    m_bindless.Reset(BINDLESS_DESCRIPTOR_CAPACITY);
    m_frameSync = nullptr;
    m_device = nullptr;
}

void DX12DescriptorHeaps::CollectCompletedFrees(uint64_t completedFenceValue)
{
    // GPU が完了したフェンス値までに返却された bindless 枠を、再利用可能へ戻す。毎フレーム呼ばれる。
    m_bindless.CollectCompleted(completedFenceValue);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvCpu() const
{
    // ImGui 用ヒープの先頭の CPU ハンドルを返す。CPU ハンドルは、CPU がディスクリプターを書き込む位置を指す。
    return m_imguiSrvHeap->GetCPUDescriptorHandleForHeapStart();
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvCpu(uint32_t index) const
{
    // ImGui 用ヒープの index 番目の CPU ハンドルを返す。先頭から index 個分のサイズだけ進める。
    auto handle = GetImGuiSrvCpu();
    handle.ptr += static_cast<SIZE_T>(index) * m_srvIncrement;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvGpu() const
{
    // ImGui 用ヒープの先頭の GPU ハンドルを返す。GPU ハンドルは、描画コマンドでシェーダーに渡すときの位置を指す。
    return m_imguiSrvHeap->GetGPUDescriptorHandleForHeapStart();
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvGpu(uint32_t index) const
{
    // ImGui 用ヒープの index 番目の GPU ハンドルを返す。
    auto handle = GetImGuiSrvGpu();
    handle.ptr += static_cast<UINT64>(index) * m_srvIncrement;
    return handle;
}

uint32_t DX12DescriptorHeaps::AllocateCpuResourceDescriptor()
{
    // CPU 専用 (シェーダーからは見えない) のディスクリプターを 1 つ確保し、その番号を返す。
    // テクスチャ作成時にここへ説明書を書いておき、後で PublishBindlessDescriptor が bindless ヒープへコピーする。
    // 足りなくなったらページ (小さなヒープ) を足して広げる。
    if (!m_device) {
        return INVALID_BINDLESS_INDEX;
    }
    // 返却済みの番号があれば再利用する。
    if (!m_cpuResourceDescriptorFreeList.empty()) {
        const uint32_t index = m_cpuResourceDescriptorFreeList.back();
        m_cpuResourceDescriptorFreeList.pop_back();
        return index;
    }
    // 番号が無効値と同じになるところまで使い切った場合は、これ以上配れない。
    if (m_cpuResourceDescriptorNext == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    // 次の番号が属するページがまだ無いので、新しいページ (CPU 専用ヒープ) を作る。
    if (m_cpuResourceDescriptorNext / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE >= m_cpuResourceDescriptorPages.size()) {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        desc.NumDescriptors = CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE;
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> page;
        /// @see https://learn.microsoft.com/en-us/windows/win32/direct3d12/creating-descriptor-heaps CPU-only descriptor staging.
        if (!CheckResult(m_device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&page)),
                         "CreateDescriptorHeap (CPU resource page)")) {
            return INVALID_BINDLESS_INDEX;
        }
        SetIndexedObjectName(page.Get(), "CPU Descriptor Page", static_cast<uint32_t>(m_cpuResourceDescriptorPages.size()));
        m_cpuResourceDescriptorPages.push_back(std::move(page));
        FBZZ_LOG_INFO("DX12Context: CPU resource descriptor page allocated (pages=%zu descriptorsPerPage=%u)",
            m_cpuResourceDescriptorPages.size(), CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE);
    }
    return m_cpuResourceDescriptorNext++;
}

void DX12DescriptorHeaps::FreeCpuResourceDescriptor(uint32_t index)
{
    // CPU 専用ディスクリプターの番号を返却し、次回の確保で再利用できるようにする。
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return;
    }
    m_cpuResourceDescriptorFreeList.push_back(index);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetCpuResourceDescriptor(uint32_t index) const
{
    // 番号から CPU 専用ディスクリプターの書き込み位置 (ハンドル) を求める。
    // 番号をページの大きさで割った商がページ、余りがページ内の位置になる。
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return {};
    }
    auto handle = m_cpuResourceDescriptorPages[index / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE]->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index % CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE) * m_srvIncrement;
    return handle;
}

uint32_t DX12DescriptorHeaps::AllocateBindlessSlot()
{
    // bindless ヒープの空き枠 (添字) を 1 つ確保する。実際の管理は DX12BindlessSlotAllocator が行う。
    return m_bindless.Allocate();
}

void DX12DescriptorHeaps::FreeBindlessSlot(uint32_t index)
{
    // bindless の枠を返却する。GPU がまだ使っているかもしれないので、すぐには再利用されない。
    // 寿命規則は `DeferRelease` と完全に揃える (フレーム記録中は次に Signal される値、フレーム外は最後に Signal 済みの値)。
    m_bindless.Free(index, m_frameSync->GetRetirementFenceValue());
}

uint32_t DX12DescriptorHeaps::PublishBindlessDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    // CPU 専用ディスクリプター (source) の中身を bindless ヒープの空き枠へコピーし、その添字を返す。
    // 返した添字をシェーダーへ渡すと、シェーダーがその番号でテクスチャを読める。
    // コピー元が無い (null ハンドル) ならコピーできない。
    if (source.ptr == 0) {
        return INVALID_BINDLESS_INDEX;
    }
    const uint32_t slot = AllocateBindlessSlot();
    if (slot == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    // ディスクリプターを 1 つ、CPU 専用ヒープから bindless ヒープへコピーする。
    // CopyDescriptorsSimple は CPU 側の操作で、GPU の実行を待たずに済む。
    m_device->CopyDescriptorsSimple(1, GetBindlessCpu(slot), source,
                                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return slot;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetBindlessCpu(uint32_t index) const
{
    // bindless ヒープの index 番目の CPU ハンドルを返す。範囲外・無効の添字なら先頭を返す。
    auto handle = m_resourceSrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return handle;
    }
    handle.ptr += static_cast<SIZE_T>(BINDLESS_HEAP_BASE + index) * m_srvIncrement;
    return handle;
}

} // namespace fbzz::renderer
