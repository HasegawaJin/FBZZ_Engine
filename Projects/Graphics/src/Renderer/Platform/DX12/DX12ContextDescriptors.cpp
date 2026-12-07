/// @file    DX12ContextDescriptors.cpp
/// @brief   DirectX 12 の記述子ヒープの作成と、ImGui・CPU 資源・bindless の記述子の確保。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Context.hpp"
#include "DX12ContextSupport.hpp"
#include "Commands/DX12FenceCompletion.hpp"
#include <Graphics/Effects/Animation/PreparedSkinning.hpp>
#include <Core/Profiler/FrameTimeline.hpp>

#include "../GpuValidation.hpp"

#include <Core/Logger/Logger.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Graphics/Renderer/Platform/RuntimePackageValidation.hpp>
#include <Core/Util/StringUtils.hpp>
#include "GraphicsRuntimeContract.hpp"
#include <cstring>
#include <cwchar>
#include <algorithm>
#include <iterator>
#include <vector>
#include <pix3.h>
#if defined(FBZZ_GPU_VALIDATION)
#include <d3d12sdklayers.h>
#endif

namespace fbzz::renderer {

using dx12_context_detail::CheckResult;

bool DX12Context::CreateDescriptorHeaps()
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

    m_rtvIncrement = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    return true;
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvCpu() const
{
    return m_imguiSrvHeap->GetCPUDescriptorHandleForHeapStart();
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvCpu(uint32_t index) const
{
    auto handle = GetImGuiSrvCpu();
    handle.ptr += static_cast<SIZE_T>(index) * m_srvIncrement;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvGpu() const
{
    return m_imguiSrvHeap->GetGPUDescriptorHandleForHeapStart();
}

D3D12_GPU_DESCRIPTOR_HANDLE DX12Context::GetImGuiSrvGpu(uint32_t index) const
{
    auto handle = GetImGuiSrvGpu();
    handle.ptr += static_cast<UINT64>(index) * m_srvIncrement;
    return handle;
}

uint32_t DX12Context::AllocateCpuResourceDescriptor()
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

void DX12Context::FreeCpuResourceDescriptor(uint32_t index)
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return;
    }
    m_cpuResourceDescriptorFreeList.push_back(index);
}

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetCpuResourceDescriptor(uint32_t index) const
{
    if (index == INVALID_BINDLESS_INDEX || index >= m_cpuResourceDescriptorNext) {
        return {};
    }
    auto handle = m_cpuResourceDescriptorPages[index / CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE]->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index % CPU_RESOURCE_DESCRIPTOR_PAGE_SIZE) * m_srvIncrement;
    return handle;
}

uint32_t DX12Context::AllocateBindlessSlot()
{
    if (!m_bindlessFreeList.empty()) {
        const uint32_t reused = m_bindlessFreeList.back();
        m_bindlessFreeList.pop_back();
        return reused;
    }
    if (m_bindlessNextSlot >= BINDLESS_DESCRIPTOR_CAPACITY) {
        // 枯渇は縮退であって異常終了ではない。ログの洪水を避けて一度だけ報告する。
        if (!m_bindlessExhaustionReported) {
            FBZZ_LOG_ERROR("DX12Context: bindless ディスクリプタ枯渇 (capacity=%u)。"
                           "以降のテクスチャはディスクリプタテーブル経路で描画します",
                           BINDLESS_DESCRIPTOR_CAPACITY);
            m_bindlessExhaustionReported = true;
        }
        return INVALID_BINDLESS_INDEX;
    }
    return m_bindlessNextSlot++;
}

void DX12Context::FreeBindlessSlot(uint32_t index)
{
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return;
    }
    // 直前まで記録したコマンドリストがこの添字を読む可能性があるため、フェンスを
    // 通過するまで再利用させない。寿命規則は `DeferRelease` と完全に揃える
    // (フレーム記録中は次に Signal される値、フレーム外は最後に Signal 済みの値)。
    const uint64_t fenceValue = IsFrameOpen() ? m_nextFenceValue
        : (m_nextFenceValue > 0 ? m_nextFenceValue - 1 : 0);
    m_bindlessPendingFrees.push_back({index, fenceValue});
}

uint32_t DX12Context::PublishBindlessDescriptor(D3D12_CPU_DESCRIPTOR_HANDLE source)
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

D3D12_CPU_DESCRIPTOR_HANDLE DX12Context::GetBindlessCpu(uint32_t index) const
{
    auto handle = m_resourceSrvHeap->GetCPUDescriptorHandleForHeapStart();
    if (index == INVALID_BINDLESS_INDEX || index >= BINDLESS_DESCRIPTOR_CAPACITY) {
        return handle;
    }
    handle.ptr += static_cast<SIZE_T>(BINDLESS_HEAP_BASE + index) * m_srvIncrement;
    return handle;
}

} // namespace fbzz::renderer
