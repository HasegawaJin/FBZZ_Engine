/// @file    AtmospherePassHandles.hpp
/// @brief   空・太陽月・体積雲・体積霧・フロクセル霧に使う資源のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Resources/Textures/SizedRenderTarget.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief 空・太陽月・体積雲・体積霧・フロクセル霧に使う資源のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct AtmospherePassHandles {

    /// @note 体積雲の作業 RT (ビュー単位)
    /// @note 雲はビューの解像度で描くので、static で共有すると SceneView と GameView が
    /// @note 1 フレーム内に寸法を取り合い、毎フレーム作り直しになる。所有は ViewRenderTargets。
    renderer::SizedRenderTarget* cloudRT      = nullptr; ///< 雲の体積散乱の評価に使う描画ターゲットとその寸法への非所有参照。
    renderer::SizedRenderTarget* cloudDepthRT = nullptr; ///< 雲の描画で参照する深度の記録に使う描画ターゲットとその寸法への非所有参照。

    /// @note フロクセル ボリューメトリック フォグ
    /// @note froxelScatter は散乱と消散の生値、froxelIntegrated は Z 積分後の
    /// @note 「加算する光 (rgb) と背景の透過率 (a)」。Composite は後者だけを読む。
    renderer::ResourceHandle<renderer::TextureTag>        froxelScatter;
    renderer::ResourceHandle<renderer::TextureTag>        froxelScatterHistory;  ///< froxelScatter の前フレーム履歴。
    renderer::ResourceHandle<renderer::TextureTag>        froxelIntegrated;  ///< Z 方向へ積分した後の、加算する光 (rgb) と背景の透過率 (a)。
    renderer::ResourceHandle<renderer::ShaderTag>         froxelInjectCS; ///< フロクセルごとの散乱光の計算に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         froxelIntegrateCS; ///< フロクセル列に沿った散乱光の積分に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> froxelFogCB; ///< カメラのフロクセル格子への霧の設定に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         skyShader; ///< スカイドームの描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         skyCloudCaptureShader; ///< 環境マップに含める雲の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         sunMoonShader; ///< 天空の太陽と月の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  skyPSO; ///< スカイドームの描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  sunMoonPSO; ///< 天空の太陽と月の描画に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::BufferTag>         skyVB;  ///< 空ドームの頂点バッファ。
    renderer::ResourceHandle<renderer::BufferTag>         skyIB;  ///< 空ドームのインデックスバッファ。
    uint32_t                                              skyIndexCount = 0;  ///< 空ドームのインデックス数。
    renderer::ResourceHandle<renderer::ConstantBufferTag> atmosphereCB; ///< 大気散乱の評価に使う定数バッファのハンドル。
    /// @note 空連動 IBL (環境システム Phase A): SkyCapture の描画先キューブマップと、
    /// @note 6 面それぞれの view/projection を渡す b0 用 CB (カメラ frameCB とは別に持つ)。
    renderer::ResourceHandle<renderer::RenderTargetTag>   skyEnvCubeRT; ///< 空の各方向のキューブマップへの描画に使う描画ターゲットのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> skyCaptureFrameCB; ///< 環境光を撮影する視点の指定に使う定数バッファのハンドル。
    /// @note ボリューム照明。
    renderer::ResourceHandle<renderer::TextureTag>        volumetricResult;
    renderer::ResourceHandle<renderer::ShaderTag>         volumetricShader; ///< ビューに沿った体積光の描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         volumetricCloudShader; ///< 雲の体積散乱の評価に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         cloudUpscaleShader; ///< ハーフ解像度→HDR 合成
    renderer::ResourceHandle<renderer::PipelineStateTag>  volumetricCloudPSO; ///< 雲の体積散乱の評価に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  volumetricCloudPremultipliedPSO; ///< 雲の premultiplied 合成専用
    renderer::ResourceHandle<renderer::ConstantBufferTag> volumetricCloudCB; ///< 雲の体積散乱の評価に使う定数バッファのハンドル。
    /// @note 3D ボリューメトリック雲ノイズ (起動時 CPU 焼き・タイラブル)。
    /// @note shape  = 128³ 低周波 Perlin-Worley + Worley FBM 帯 (RGBA)
    /// @note detail = 32³  高周波 Worley FBM (縁の侵食用)
    renderer::ResourceHandle<renderer::TextureTag>        cloudShapeTex;
    renderer::ResourceHandle<renderer::TextureTag>        cloudDetailTex;  ///< 雲のディテール用ノイズテクスチャ。
};

}
