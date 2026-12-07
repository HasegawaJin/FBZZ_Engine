/// @file    DX12RendererSupport.hpp
/// @brief   DX12Renderer の複数の実装ファイル (Draw・Compute) が共有する小さな補助。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once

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

} // namespace fbzz::renderer::dx12_renderer_detail
