/// @file    DX12ResourceHeap.cpp
/// @brief   配置リソースの置き場になる DirectX 12 のヒープの作成と遅延解放。
/// @author  Hasegawa Jin
/// @date    2026-12-11
#include "DX12ResourceHeap.hpp"

#include "../DX12Context.hpp"
#include "../DX12ObjectNaming.hpp"
#include "../DX12ResourceDescs.hpp"
#include <Core/Logger/Logger.hpp>

namespace fbzz::renderer {
namespace {

/// 置ける資源の種類を D3D12 のヒープフラグへ変える。Tier 2 の ALL は制限なし。
D3D12_HEAP_FLAGS ToHeapFlags(ResourceHeapKind kind)
{
    switch (kind) {
    case ResourceHeapKind::RT_DS_TEXTURES:
        return D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
    case ResourceHeapKind::NON_RT_DS_TEXTURES:
        return D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    case ResourceHeapKind::BUFFERS:
        return D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    case ResourceHeapKind::ALL:
        break;
    }
    return D3D12_HEAP_FLAG_NONE;
}

} // namespace

// 後始末。GPU が使い終わるまで待ってから解放するよう予約する (置いた資源の遅延解放と同じフェンスで回収される)。
DX12ResourceHeap::~DX12ResourceHeap()
{
    if (m_context) {
        m_context->GetFrameSync().DeferRelease(m_heap);
    }
}

// ヒープを作る。大きさは D3D12 が要求する 64 KiB の倍数へ切り上げる。
bool DX12ResourceHeap::Init(DX12Context* context, const ResourceHeapDesc& desc)
{
    if (!context || desc.sizeBytes == 0) {
        return false;
    }
    m_context = context;
    m_kind = desc.kind;
    m_sizeBytes = (desc.sizeBytes + D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT - 1)
                  / D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT * D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    D3D12_HEAP_DESC heapDesc{};
    heapDesc.SizeInBytes = m_sizeBytes;
    heapDesc.Properties = HeapProps(D3D12_HEAP_TYPE_DEFAULT);
    heapDesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    heapDesc.Flags = ToHeapFlags(desc.kind);
    if (FAILED(context->GetDevice()->CreateHeap(&heapDesc, IID_PPV_ARGS(&m_heap)))) {
        FBZZ_LOG_ERROR("DX12ResourceHeap: CreateHeap failed (%llu bytes)", static_cast<unsigned long long>(m_sizeBytes));
        return false;
    }
    SetObjectName(m_heap.Get(), desc.name != nullptr ? desc.name : "ResourceHeap");
    return true;
}

} // namespace fbzz::renderer
