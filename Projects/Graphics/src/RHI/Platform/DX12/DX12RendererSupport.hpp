/// @file    DX12RendererSupport.hpp
/// @brief   DX12Renderer のの描画・Compute の記録部品 (DX12DrawRecorder・DX12ComputeRecorder) が共有する小さな補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include "DX12RootBindingCache.hpp"
#include "Resources/DX12ConstantBuffer.hpp"
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <d3d12.h>

namespace fbzz::renderer::dx12_renderer_detail {

/// @brief 指定スロットの範囲に同じ世代・所有者の資源がすでに束縛されているか調べる。
bool ContainsBinding(const auto& bindings, const auto& target)
{
    for (const auto& binding : bindings) {
        if (binding == target) {
            return true;
        }
    }
    return false;
}

/// @brief 定数バッファのハンドルを GPU アドレスへ変換する。未指定なら全部 0 の共通バッファのアドレスを返す。
/// @param[in] rootBindings フレーム共通の既定アドレス (全部 0 の定数バッファ) を持つルート引数の記憶。
/// @param[in] handle 定数バッファのハンドル。無効なら未指定として扱う。
/// @param[in,out] resources ハンドルを実体へ引く資源管理。
/// @return GPU アドレス。解放済みのハンドルなら 0 (呼び出し側は準備失敗として扱う)。
inline D3D12_GPU_VIRTUAL_ADDRESS ResolveConstantAddress(const DX12RootBindingCache& rootBindings,
    ResourceHandle<ConstantBufferTag> handle, ResourceManager& resources)
{
    // 未指定ならゼロ埋めの共通バッファを返す。解放済みハンドルは 0 を返し、描画側が準備失敗として捨てる。
    if (!handle.IsValid()) {
        return rootBindings.GetNullConstantAddress();
    }
    auto* buffer = resources.Get(handle);
    if (!buffer) {
        return 0;
    }
    return static_cast<DX12ConstantBuffer*>(buffer)->PrepareForSubmit();
}

} // namespace fbzz::renderer::dx12_renderer_detail
