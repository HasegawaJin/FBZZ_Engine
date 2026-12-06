/// @file    SkinningPassHandles.hpp
/// @brief   GPU スキニングとバインドポーズ変形に使うシェーダー・定数バッファのハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief GPU スキニングとバインドポーズ変形に使うシェーダー・定数バッファのハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct SkinningPassHandles {
    renderer::ResourceHandle<renderer::ConstantBufferTag> bindPoseSkinningCB; ///< 現在の姿勢とバインド姿勢の両方が未解決のときに使う単位行列パレット。
    /// @note コンピュートスキニング — ボーン変形を 1 フレーム 1 回だけ計算して各パスで共有する。
    renderer::ResourceHandle<renderer::ShaderTag>         skinningComputeCS; ///< ボーン変換による頂点の変形に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> skinningCB; ///< ボーン変換による頂点の変形に使う定数バッファのハンドル。
};

}
