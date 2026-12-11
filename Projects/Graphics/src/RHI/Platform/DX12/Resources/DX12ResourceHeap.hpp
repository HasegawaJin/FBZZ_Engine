/// @file    DX12ResourceHeap.hpp
/// @brief   配置リソース (placed resource) の置き場になる DirectX 12 のヒープ。
/// @author  Hasegawa Jin
/// @date    2026-12-11
/// @note 寿命の重ならない一時資源どうしが同じ GPU メモリを使い回すために、レンダーグラフが作る。
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-createheap ID3D12Device::CreateHeap
/// @see https://learn.microsoft.com/en-us/windows/win32/api/d3d12/ne-d3d12-d3d12_resource_heap_tier D3D12_RESOURCE_HEAP_TIER
#pragma once
#include <Graphics/Api.hpp>

#include <Graphics/RHI/Resources/ResourceHeap.hpp>
#include <d3d12.h>
#include <wrl/client.h>

namespace fbzz::renderer {

class DX12Context;

/// @brief ID3D12Heap を持つヒープ。DEFAULT (GPU 専用) のメモリだけを扱う。
class DX12ResourceHeap final : public IResourceHeap {
public:
    /// @brief GPU が使い終わるまで待ってからヒープを解放するよう予約する。
    FBZZ_GRAPHICS_API ~DX12ResourceHeap() override;
    /// @brief ヒープを作る。
    /// @param[in] context デバイスを持つコンテキスト。
    /// @param[in] desc 大きさと置ける資源の種類。大きさは 64 KiB の倍数へ切り上げる。
    /// @return 作れたら true。
    FBZZ_GRAPHICS_API bool Init(DX12Context* context, const ResourceHeapDesc& desc);
    [[nodiscard]] uint64_t GetSizeBytes() const override { return m_sizeBytes; }
    [[nodiscard]] ResourceHeapKind GetKind() const override { return m_kind; }
    /// @brief 置いた資源の作成に渡す ID3D12Heap。
    [[nodiscard]] ID3D12Heap* GetHeap() const { return m_heap.Get(); }

private:
    DX12Context* m_context = nullptr; ///< 所有しない DX12 コンテキスト。遅延解放に使う。
    Microsoft::WRL::ComPtr<ID3D12Heap> m_heap; ///< ヒープ本体。
    uint64_t m_sizeBytes = 0; ///< 切り上げ後の大きさ [byte]。
    ResourceHeapKind m_kind = ResourceHeapKind::ALL; ///< 置ける資源の種類。
};

} // namespace fbzz::renderer
