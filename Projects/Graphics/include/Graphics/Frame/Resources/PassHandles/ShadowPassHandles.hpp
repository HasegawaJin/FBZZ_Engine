/// @file    ShadowPassHandles.hpp
/// @brief   シャドウマップと光源 Cookie の描画に使うシェーダー・定数バッファ・深度のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief シャドウマップと光源 Cookie の描画に使うシェーダー・定数バッファ・深度のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct ShadowPassHandles {
    renderer::ResourceHandle<renderer::TextureTag> shadowDepthTex;  ///< 影の深度を描くテクスチャ。
    renderer::ResourceHandle<renderer::ShaderTag>         shadowShader; ///< 光源から見た深度の記録に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         shadowSkinnedShader; ///< スキニングした形状のシャドウ深度描画に使うシェーダーのハンドル。
    /// @note shadowShader のインスタンシング変種。world を b1 でなく VS の t0 から引く。
    /// @note 無効なら EmitShadowCasters は束ねずに 1 件ずつ出す (絵は変わらない)。
    /// @see Docs/design/gpu-instancing.md
    renderer::ResourceHandle<renderer::ShaderTag>         shadowInstancedShader; ///< インスタンスをまとめたシャドウ深度描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> shadowCB; ///< 光源から見た深度の記録に使う定数バッファのハンドル。

    /// @note Spot / Point シャドウ
    /// @note Directional の CSM (shadowMapRT) とは別のアトラス。t28 へ束縛する。
    /// @note CSM のタイル数は視錐台の分割で、こちらは影付きライトの本数で決まる。
    /// @note 面積を奪い合わせると、ライトを 1 つ置いただけで遠景カスケードが粗くなる。
    renderer::ResourceHandle<renderer::ConstantBufferTag> punctualShadowCB; ///< 局所光源のシャドウアトラスと投影の設定に使う定数バッファのハンドル。

    /// @note ライト Cookie (投影テクスチャ)
    /// @note 複数の Cookie を 1 枚へ敷き詰めたアトラス。t31 へ束縛する。
    /// @note 1 回の PS 呼び出しの中でまとめて評価するので、ライトごとに差し替えられない。
    renderer::ResourceHandle<renderer::ShaderTag>         cookieBlitShader; ///< ライトクッキーのアトラスへの転写に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> cookieBlitCB; ///< ライトクッキーのアトラスへの転写に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  cookieBlitPSO; ///< ライトクッキーのアトラスへの転写に使うパイプライン状態のハンドル。
};

}
