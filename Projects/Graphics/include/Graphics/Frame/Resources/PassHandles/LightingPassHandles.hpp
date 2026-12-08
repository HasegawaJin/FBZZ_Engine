/// @file    LightingPassHandles.hpp
/// @brief   GBuffer・ライティング・クラスタ・IBL・ライトプローブ・反射プローブ捕捉に使う資源のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief GBuffer・ライティング・クラスタ・IBL・ライトプローブ・反射プローブ捕捉に使う資源のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct LightingPassHandles {
    renderer::ResourceHandle<renderer::ShaderTag>         gbufferShader; ///< 不透明面の G-buffer への記録に使うシェーダーのハンドル。
    /// @note gbufferShader のインスタンシング変種。
    /// @note 無効なら GBuffer パスは束ねずに 1 件ずつ出す (絵は変わらない)。
    /// @see Docs/design/gpu-instancing.md
    renderer::ResourceHandle<renderer::ShaderTag>         gbufferInstancedShader; ///< インスタンスをまとめた G-buffer 描画に使うシェーダーのハンドル。
    /// @note gbufferShader のスキンド変種。b7 のパレットで VS が変形する。
    /// @note コンピュートスキニングが効いていれば使わない (変形済みの頂点を素の GBuffer で描く)。
    /// @see Docs/design/pipeline-boundary.md §3
    renderer::ResourceHandle<renderer::ShaderTag>         gbufferSkinnedShader; ///< スキニングした形状の G-buffer 描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         deferredLightingShader; ///< G-buffer に記録した面のライティングに使うシェーダーのハンドル。

    /// @note クラスタライトカリング (Forward+ / Deferred+)
    /// @note punctualLightBuffer は PS の t29 / CS の t14 へ、clusterIndexBuffer は PS の t30 /
    /// @note CS の u2 へ束縛する。clusterCB (b9) はモードとグリッド係数を運ぶ。
    renderer::ResourceHandle<renderer::StructuredBufferTag> punctualLightBuffer;
    renderer::ResourceHandle<renderer::StructuredBufferTag> clusterIndexBuffer;  ///< クラスタごとのライト番号リスト。
    renderer::ResourceHandle<renderer::ConstantBufferTag>   clusterCB; ///< クラスター照明のタイル・深度分割に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>           clusterCullCS; ///< クラスターごとの局所光源の選別に使うコンピュートシェーダーのハンドル。
    /// @note clusterCB と同じ内容で、供給モードだけ Linear に固定した版。
    /// @note クラスタリストはメインカメラの視錐台に対して 1 回だけ作られるので、別視点の
    /// @note パス (リフレクションプローブ) が引くとまったく別の場所のライトを拾う。
    renderer::ResourceHandle<renderer::ConstantBufferTag>   clusterLinearCB; ///< 線形の深度分割を使うクラスター照明に使う定数バッファのハンドル。
    /// @note 画像ベース照明 (IBL)。
    /// @note テクスチャハンドルは ResourceManager から取得した静的リソースで、
    /// @note シーンのスカイドームが変わるまで再ロード不要。
    renderer::ResourceHandle<renderer::TextureTag>        iblIrradiance;   ///< Diffuse irradiance cubemap
    renderer::ResourceHandle<renderer::TextureTag>        iblPrefilter;    ///< Specular prefiltered cubemap
    renderer::ResourceHandle<renderer::TextureTag>        iblBrdfLut;      ///< BRDF 積分 LUT (512x512 R16G16F)
    renderer::ResourceHandle<renderer::ShaderTag>         iblBrdfBakeShader; ///< CS: BRDF LUT をスタートアップ時に焼く
    renderer::ResourceHandle<renderer::RenderTargetTag>   iblBrdfLutRT;    ///< BRDF LUT bake 用 RT (静的)
    /// @note 照明プローブボリューム
    /// @note このフレームのライティングが引く SH ボリューム。[0] = 内側 (t22)、[1] = 外側 (t21)。無効ハンドルなら束縛しない。
    renderer::ResourceHandle<renderer::TextureTag>        lightProbeSH[2];
    renderer::ResourceHandle<renderer::TextureTag>        lightProbeVisibility[2];  ///< ライトプローブ可視性テクスチャ (2 枚)。
    /// @note 6 面を SH へ射影する CS と、その定数 (b0)。
    renderer::ResourceHandle<renderer::ShaderTag>         lightProbeProjectCS; ///< キャプチャ結果の照明プローブへの投影に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightProbeProjectCB; ///< キャプチャ結果の照明プローブへの投影に使う定数バッファのハンドル。
    /// @note 壁に埋まったプローブを周りで埋める CS と、その定数 (b0)。
    renderer::ResourceHandle<renderer::ShaderTag>         lightProbeDilateCS; ///< 照明プローブの値の近傍への拡張に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightProbeDilateCB; ///< 照明プローブの値の近傍への拡張に使う定数バッファのハンドル。
    /// @note 面の表裏だけを書くシェーダー (カリング無し PSO で描く)。
    renderer::ResourceHandle<renderer::ShaderTag>         lightProbeFacingShader; ///< 照明プローブから見た面の向きの計測に使うシェーダーのハンドル。
    /// @note 捕捉の面ごとの b0。カメラの frameCB を上書きしないために分ける。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightProbeCaptureFrameCB; ///< 照明プローブのベイク視点の指定に使う定数バッファのハンドル。
    /// @note 捕捉で描くマテリアルが読む b8。画面空間 AO など «メインカメラの画面» に依存する項を切った写し。
    renderer::ResourceHandle<renderer::ConstantBufferTag> lightProbeCaptureAdvancedCB; ///< 照明プローブのベイク時の描画効果の設定に使う定数バッファのハンドル。
    /// @note ビューが所有する、描画用に正規化済みの GBuffer スナップショット。ResourceManager が異なると同一の数値が別のハンドルを指し得る。
    renderer::ResourceHandle<renderer::ConstantBufferTag> gbufferMaterialCB; ///< G-buffer に格納する材質の指定に使う定数バッファのハンドル。
    /// @note ReflectionProbe 捕捉専用。主ビューの b4/b12 を変更せず、camera-dependent shadow/cookie は unavailable。
    renderer::ResourceHandle<renderer::ConstantBufferTag> reflectionProbeCaptureShadowCB; ///< 反射プローブの撮影時の影の設定に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> reflectionProbeCapturePunctualCB; ///< 反射プローブの撮影時の局所光源の設定に使う定数バッファのハンドル。
    /// @note 鏡などの面撮影専用の b8。主ビューの b8 を変更せずに、画面空間の項を切った写しを置く。
    renderer::ResourceHandle<renderer::ConstantBufferTag> surfaceCaptureAdvancedCB; ///< 面撮影の材質が読む描画効果の設定に使う定数バッファのハンドル。
};

}
