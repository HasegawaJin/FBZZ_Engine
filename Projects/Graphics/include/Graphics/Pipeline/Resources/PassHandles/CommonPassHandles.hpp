/// @file    CommonPassHandles.hpp
/// @brief   フレーム・オブジェクト・ライトの共通定数と既定のパイプライン状態のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Pipeline/Resources/RenderConstants.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief フレーム・オブジェクト・ライトの共通定数と既定のパイプライン状態のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct CommonPassHandles {
    /// @note 全画面コピー。読みながら書けない場所で «今の絵» を退避するのに使う。
    renderer::ResourceHandle<renderer::ShaderTag> copyColorShader; ///< 描画済みのカラー画像の転送に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> frameCB; ///< ビューとカメラのフレーム定数の転送に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> objectCB; ///< オブジェクトごとの変換と描画設定の転送に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightCB; ///< 光源情報の転送に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  defaultPSO; ///< 通常のラスタ描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  wireframePSO; ///< ワイヤーフレーム描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         depthCopyShader; ///< 後続パスが参照する深度のコピーに使うシェーダーのハンドル。

    /// @note 描画効果の共通設定

    /// @note AdvancedGraphics 共用定数バッファ (b8)
    renderer::ResourceHandle<renderer::ConstantBufferTag> advancedGraphicsCB; ///< ビュー単位の描画効果の設定に使う定数バッファのハンドル。
};

}
