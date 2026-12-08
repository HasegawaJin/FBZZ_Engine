/// @file    ScreenSpacePassHandles.hpp
/// @brief   SSAO・GTAO・接触影・SSR・レイ反射の画面空間効果に使う資源のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief SSAO・GTAO・接触影・SSR・レイ反射の画面空間効果に使う資源のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct ScreenSpacePassHandles {
    renderer::ResourceHandle<renderer::TextureTag> ssaoRaw;  ///< ノイズ除去前の SSAO テクスチャ。
    renderer::ResourceHandle<renderer::ShaderTag> ssaoShader; ///< 画面深度からの環境遮蔽の算出に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> ssaoBlurShader; ///< 画面空間の環境遮蔽の平滑化に使うシェーダーのハンドル。
    /// @note スクリーンスペース反射 (SSR)。
    renderer::ResourceHandle<renderer::TextureTag>        ssrResult;       ///< SSR Compute 出力テクスチャ
    renderer::ResourceHandle<renderer::ShaderTag>         ssrShader;       ///< CS
    renderer::ResourceHandle<renderer::ShaderTag>         ssrResolveShader; ///< スクリーン空間の反射結果の解決に使うシェーダーのハンドル。
    /// @note a=1 は重み付け済み鏡面間接光、a=2 はガラスの全放射輝度。a=0 は従来反射へ戻す。
    renderer::ResourceHandle<renderer::TextureTag>        rayReflectionResult;
    /// @note 画面空間の環境遮蔽 (GTAO)。
    renderer::ResourceHandle<renderer::TextureTag>        gtaoRaw;
    renderer::ResourceHandle<renderer::ShaderTag>         gtaoShader; ///< 画面深度からの GTAO の算出に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         gtaoBlurShader; ///< GTAO で求めた遮蔽量の平滑化に使うシェーダーのハンドル。
    /// @note 接触影。
    renderer::ResourceHandle<renderer::ShaderTag>         contactShadowShader; ///< 深度を使ったスクリーン空間の接触影の計算に使うシェーダーのハンドル。
};

}
