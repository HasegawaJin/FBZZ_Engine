/// @file    DX12DescriptorHeaps.cpp
/// @brief   DirectX 12 の SRV 記述子ヒープの作成と、ImGui・CPU 資源・bindless の記述子の確保。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12DescriptorHeaps.hpp"
#include "DX12CheckResult.hpp"
#include "DX12FrameSync.hpp"
#include <Core/Logger/Logger.hpp>

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

bool DX12DescriptorHeaps::Initialize(ID3D12Device* device, DX12FrameSync& frameSync)
{
    m_device = device;
    m_frameSync = &frameSync;
    m_bindless.Reset(BINDLESS_DESCRIPTOR_CAPACITY);

    D3D12_DESCRIPTOR_HEAP_DESC srvDesc{};
    srvDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvDesc.NumDescriptors = IMGUI_DESCRIPTOR_CAPACITY;
    srvDesc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_imguiSrvHeap)), "ImGui SRV Heap の生成")) {
        return false;
    }

    // bindless 一本になったので、このヒープは永続レンジそのもの。
    // 添字はヒープ先頭からの位置 (`BINDLESS_HEAP_BASE` = 0)。
    srvDesc.NumDescriptors = BINDLESS_HEAP_BASE + BINDLESS_DESCRIPTOR_CAPACITY;
    if (!CheckResult(m_device->CreateDescriptorHeap(&srvDesc, IID_PPV_ARGS(&m_resourceSrvHeap)), "Resource SRV Heap の生成")) {
        return false;
    }

    // bindless では «束縛されていない» を添字 `INVALID_BINDLESS_INDEX` で表すため、
    // null ビューは要らない。

    m_srvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return true;
}

void DX12DescriptorHeaps::Shutdown()
{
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
    m_bindless.CollectCompleted(completedFenceValue);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvCpu() const
{
    return m_imguiSrvHeap->GetCPUDescriptorHandleForHeapStart();
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvCpu(uint32_t index) const
{
    auto handle = GetImGuiSrvCpu();
    handle.ptr += static_cast<SIZE_T>(index) * m_srvIncrement;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvGpu() const
{
    return m_imguiSrvHeap->GetGPUDescriptorHandleForHeapStart();
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetImGuiSrvGpu(uint32_t index) const
{
    auto handle = GetImGuiSrvGpu();
    handle.ptr += static_cast<UINT64>(index) * m_srvIncrement;
    return handle;
}

uint32_t DX12DescriptorHeaps::AllocateCpuResourceDescriptor()
{
    if (!m_device) {
        return INVALID_BINDLESS_INDEX;
    }
    if (!m_cpuResourceDescriptorFreeList.empty()) {
        const uint32_t index = m_cpuResourceDescriptorFreeList.back();
        m_cpuResourceDescriptorFreeList.pop_back();
        return index;
    }
    if (m_cpuResourceDescriptorNext == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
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
        m_cpuResourceDescriptorPages.push_back(std::move(page));
        FBZZ_LOG_INFO("DX12Context: CPU resource descriptor page allocated (pages=%zu descriptorsPerPage=%u)",
            m_cpuResourceDescriptorPages.size(), CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE);
    }
    return m_cpuResourceDescriptorNext++;
}

void DX12DescriptorHeaps::FreeCpuResourceDescriptor(uint32_t index)
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return;
    }
    m_cpuResourceDescriptorFreeList.push_back(index);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetCpuResourceDescriptor(uint32_t index) const
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return {};
    }
    auto handle = m_cpuResourceDescriptorPages[index / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE]->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index % CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE) * m_srvIncrement;
    return handle;
}

uint32_t DX12DescriptorHeaps::AllocateBindlessSlot()
{
    return m_bindless.Allocate();
}

void DX12DescriptorHeaps::FreeBindlessSlot(uint32_t index)
{
    // 寿命規則は `DeferRelease` と完全に揃える (フレーム記録中は次に Signal される値、フレーム外は最後に Signal 済みの値)。
    m_bindless.Free(index, m_frameSync->GetRetirementFenceValue());
}

uint32_t DX12DescriptorHeaps::PublishBindlessDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE source)
{
    if (source.ptr == 0) {
        return INVALID_BINDLESS_INDEX;
    }
    const uint32_t slot = AllocateBindlessSlot();
    if (slot == INVALID_BINDLESS_INDEX) {
        return INVALID_BINDLESS_INDEX;
    }
    m_device->CopyDescriptorsSimple(1, GetBindlessCpu(slot), source,
                                    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return slot;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12DescriptorHeaps::GetBindlessCpu(uint32_t index) const
{
    auto handle = m_resourceSrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return handle;
    }
    handle.ptr += static_cast<SIZE_T>(BINDLESS_HEAP_BASE + index) * m_srvIncrement;
    return handle;
}

} // namespace fbzz::renderer
