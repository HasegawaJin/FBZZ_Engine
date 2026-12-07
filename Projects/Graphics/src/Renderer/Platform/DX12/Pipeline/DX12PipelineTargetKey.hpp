/// @file    DX12PipelineTargetKey.hpp
/// @brief   PSO の鍵に入る描画先の部分 (色の形式・枚数・Reversed-Z・ステンシル) を、要求と描画で同じ規則で作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 資源も GPU も引かない値だけの関数なので、単体テストで「要求の鍵 == 描画の鍵」を確かめられる。
#pragma once
#include <Graphics/Renderer/Resources/Format.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>

#include <cstdint>
#include <dxgiformat.h>

namespace fbzz::renderer {

/// @brief Format を DXGI_FORMAT へ変換する。DX12RenderTarget が資源を作るときと PSO の鍵が同じ対応を使う。
/// @param[in] format バックエンド非依存の色の形式。
[[nodiscard]] inline DXGI_FORMAT ToDxgiFormat(Format format)
{
    switch (format) {
    case Format::RGBA16F:
        return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case Format::RGBA8:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case Format::R11G11B10F:
        return DXGI_FORMAT_R11G11B10_FLOAT;
    case Format::RG16F:
        return DXGI_FORMAT_R16G16_FLOAT;
    case Format::R16F:
        return DXGI_FORMAT_R16_FLOAT;
    case Format::R8:
        return DXGI_FORMAT_R8_UNORM;
    case Format::RGBA32F:
        return DXGI_FORMAT_R32G32B32A32_FLOAT;
    }
    return DXGI_FORMAT_R16G16B16A16_FLOAT;
}

/// @brief PSO の鍵のうち、描画先で決まる 4 つの値。
struct DX12PipelineTargetKey {
    DXGI_FORMAT colorFormat = DXGI_FORMAT_UNKNOWN; ///< 色面の形式。MRT では先頭の面の形式。
    uint32_t colorCount = 0; ///< 同時に書く色面の数。
    bool reversedZ = false; ///< 深度が Reversed-Z か。
    bool withStencil = false; ///< 深度面が S8 を持つか。

    bool operator==(const DX12PipelineTargetKey&) const = default;
};

/// @brief 束縛中の描画先の資源から読み取った値。
struct DX12TargetObservation {
    DXGI_FORMAT colorFormat = DXGI_FORMAT_UNKNOWN; ///< 資源の色の形式。
    uint32_t colorCount = 0; ///< 資源が持つ色面の数。
    bool reversedZ = false; ///< 資源の深度が Reversed-Z か。
    bool withStencil = false; ///< 資源の深度面が S8 を持つか。
};

/// @brief 描画先の資源から鍵を作る。描画時 (ResolveDrawPipeline) と、layout の無い要求が同じ規則を使う。
/// @param[in] explicitColorCount SetRenderTargetColors で束縛した色面の数。0 なら通常の描画先かバックバッファ。
/// @param[in] target 束縛中の描画先 (MRT では先頭の面の資源)。nullptr ならバックバッファ。
/// @param[in] backBufferFormat バックバッファの形式。
/// @note MRT を明示した描画は深度を束縛しないので、Reversed-Z とステンシルは常に false。
[[nodiscard]] inline DX12PipelineTargetKey MakeTargetKey(uint32_t explicitColorCount, const DX12TargetObservation* target,
                                                        DXGI_FORMAT backBufferFormat)
{
    DX12PipelineTargetKey key;
    key.colorFormat = target ? target->colorFormat : backBufferFormat;
    key.colorCount = explicitColorCount;
    if (key.colorCount == 0) {
        key.colorCount = target ? target->colorCount : 1u;
    }
    key.reversedZ = explicitColorCount == 0 && target && target->reversedZ;
    key.withStencil = explicitColorCount == 0 && target && target->withStencil;
    return key;
}

/// @brief 要求の明示構成 (PipelineTargetLayout) から鍵を作る。資源を引かないので描画先が未作成でも使える。
/// @param[in] layout 要求が明示した描画先の構成。
[[nodiscard]] inline DX12PipelineTargetKey MakeTargetKey(const PipelineTargetLayout& layout)
{
    DX12PipelineTargetKey key;
    key.colorFormat = ToDxgiFormat(layout.colorFormats[0]);
    key.colorCount = layout.colorCount;
    key.reversedZ = layout.reversedZ;
    key.withStencil = layout.withStencil;
    return key;
}

} // namespace fbzz::renderer
