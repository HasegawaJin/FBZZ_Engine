/// @file    DX12ResourceDescs.hpp
/// @brief   DX12 のバッファ・ヒープの記述 (D3D12_RESOURCE_DESC / D3D12_HEAP_PROPERTIES) を作る共通の小関数。
/// @author  Hasegawa Jin
/// @date    2026-12-09
#pragma once
#include <d3d12.h>

namespace fbzz::renderer {

/// @brief ヒープの種類だけを指定した設定を作る。
/// @param[in] type ヒープの種類 (UPLOAD・DEFAULT・READBACK など)。
/// @return Type だけを設定した D3D12_HEAP_PROPERTIES。ほかの項目は 0 (既定)。
[[nodiscard]] inline D3D12_HEAP_PROPERTIES HeapProps(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type = type;
    return props;
}

/// @brief 1 次元のバッファ資源の記述を作る。
/// @param[in] width バッファの大きさ [byte]。
/// @return 行優先の 1 次元バッファの D3D12_RESOURCE_DESC。Flags は 0 (必要なら呼び出し側で足す)。
[[nodiscard]] inline D3D12_RESOURCE_DESC MakeBufferResourceDesc(UINT64 width)
{
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = width;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return desc;
}

} // namespace fbzz::renderer
