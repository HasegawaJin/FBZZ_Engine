/// @file    PostProcessPassHandles.hpp
/// @brief   Bloom・合成・FXAA・拡縮・露出・TAA・モーションブラー・レンズフレアなどポスト処理に使う資源のハンドル。
/// @author  Hasegawa Jin
/// @date    2026-12-06
#pragma once
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Resources/Format.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>
#include <vector>

namespace fbzz::renderer {

/// @brief TAA の色と深度の履歴 (ping-pong の 1 組) の記述子。資源の作成と PSO の要求が同じ値を使う。
inline constexpr RenderTargetDesc TAA_HISTORY_DESC{2, Format::RGBA16F, false};
/// @brief TAA の位相別の未蓄積色の記述子。資源の作成と PSO の要求が同じ値を使う。
inline constexpr RenderTargetDesc TAA_PHASE_DESC{1, Format::RGBA16F, false};

/// @brief Bloom・合成・FXAA・拡縮・露出・TAA・モーションブラー・レンズフレアなどポスト処理に使う資源のハンドル。
/// @note RenderPassHandles が 1 ビュー分に束ねる機能別資源の 1 つ。メンバー名は束ねる前と同じ。
/// @see Docs/design/graphics-library.md
struct PostProcessPassHandles {
    renderer::ResourceHandle<renderer::RenderTargetTag> customPostProcessRT[2]; ///< ユーザー定義のポスト処理に使う描画ターゲットのハンドル。
    /// @note Bloom のミップ連鎖と、各段の実寸。テクセルサイズを CB へ入れるのに要る。
    /// @note GetDimensions で引けなくはないが、書き込み先しか分からないため
    /// @note 「読み込み元のテクセルサイズ」は CPU 側から渡す必要がある。
    renderer::ResourceHandle<renderer::TextureTag> bloomChain[kBloomMipCount];
    /// @note 足し戻しの書き先。読みながら書けないので、ダウンサンプル用とは別に持つ。
    renderer::ResourceHandle<renderer::TextureTag> bloomUpChain[kBloomMipCount];
    uint32_t bloomChainWidth[kBloomMipCount]  = {};  ///< ブルームチェーンの各 mip の幅 [px]。
    uint32_t bloomChainHeight[kBloomMipCount] = {};  ///< ブルームチェーンの各 mip の高さ [px]。
    renderer::ResourceHandle<renderer::TextureTag> bloomHalf;   ///< = bloomChain[0]
    renderer::ResourceHandle<renderer::TextureTag> fxaaInput;  ///< FXAA が読む入力テクスチャ。
    renderer::ResourceHandle<renderer::TextureTag> postProcessInput;  ///< ポストプロセス段が読む入力テクスチャ。
    renderer::ResourceHandle<renderer::ShaderTag> bloomDownShader; ///< 高輝度成分の縮小と Bloom のミップ生成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> bloomUpShader; ///< 小さいミップからの Bloom の合成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> compositeShader; ///< 描画済みの各画像の最終合成に使うシェーダーのハンドル。
    /// @note 縮小して走ったカスタムパスの結果を実寸へ戻す。
    renderer::ResourceHandle<renderer::ShaderTag> customComposeShader; ///< カスタム効果の画像合成に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag> fxaaShader; ///< 画面空間の輪郭に対する FXAA 処理に使うシェーダーのハンドル。
    /// @note 内部解像度の最終画を出力先の実寸へ引き伸ばす。等倍のフレームでは使わない。
    renderer::ResourceHandle<renderer::ShaderTag> upscaleShader; ///< 描画した画像の出力解像度への拡大に使うシェーダーのハンドル。
    /// @note 内部解像度が出力より大きいとき (スーパーサンプリング) に、出力 1 画素の足跡を平均して縮める。
    renderer::ResourceHandle<renderer::ShaderTag> downscaleShader; ///< 描画結果の縮小に使うシェーダーのハンドル。
    std::vector<renderer::ResourceHandle<renderer::ShaderTag>> customPostProcessShaders;  ///< カスタムポストプロセスのシェーダー。効果の登録順に並ぶ。
    renderer::ResourceHandle<renderer::PipelineStateTag> postprocPSO; ///< ポストプロセスによる画面効果の合成に使うパイプライン状態のハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag> postprocCB; ///< ポストプロセスによる画面効果の合成に使う定数バッファのハンドル。
    /// @note モーションベクター
    /// @note RG = 現 UV - 前フレーム UV、B = 書き込み済みフラグ。TAA / MotionBlur が t26 で読む。
    /// @note RGBA16F を使うのは RenderTargets().Create にフォーマット引数が無く RG16F を作れないため。
    renderer::ResourceHandle<renderer::ShaderTag>         velocityShader; ///< 画面上の移動量の記録に使うシェーダーのハンドル。
    /// @note velocityShader のインスタンシング変種。b1 の 2 枠目 (prevWorld) も per-instance で運ぶ。
    /// @note 無効なら束ねずに 1 件ずつ出す (絵は変わらない)。
    /// @see Docs/design/gpu-instancing.md
    renderer::ResourceHandle<renderer::ShaderTag>         velocityInstancedShader; ///< インスタンスごとの画面上の移動量の記録に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         velocitySkinnedShader; ///< スキニングした形状の画面上の移動量の記録に使うシェーダーのハンドル。

    /// @note 自動露出 (眼の順応)
    /// @note exposureHistogram は毎フレーム作り直す作業領域、exposureResult は
    /// @note 「順応済みの平均輝度」1 要素でフレームをまたいで生き続ける状態。
    /// @note どちらもビュー単位 (SceneView と GameView で順応の状態を共有すると、互いの明るさへ
    /// @note 引きずられて露出が振れる)。正本は RenderSystem の ViewRenderTargets。
    renderer::ResourceHandle<renderer::StructuredBufferTag> exposureHistogram;
    renderer::ResourceHandle<renderer::StructuredBufferTag> exposureResult;  ///< 自動露出の結果を保持する構造化バッファ。
    /// @note 最後に順応をリセットした世代。RequestAutoExposureReset() が全体の世代を進め、
    /// @note 各ビューは自分の値と食い違ったフレームで 1 度だけリセットする。0 = まだ一度も走っていない。
    /// @note この構造体はフレームごとに作り直されるので、正本は ViewRenderTargets が持つ。
    uint32_t exposureResetGeneration = 0;
    renderer::ResourceHandle<renderer::ShaderTag>           exposureHistogramCS; ///< 自動露出用の輝度ヒストグラムの集計に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>           exposureAverageCS; ///< 輝度の集計からの露出算出に使うコンピュートシェーダーのハンドル。
    renderer::ResourceHandle<renderer::ConstantBufferTag>   exposureCB; ///< 自動露出の算出に使う定数バッファのハンドル。
    /// @note 時間方向アンチエイリアシング (TAA)。
    /// @note taaHistory は前フレームの TAA 出力を保持する永続 RT。解像度変更時のみ
    /// @note 再生成し、毎フレーム ping-pong で入れ替える。
    renderer::ResourceHandle<renderer::RenderTargetTag>   taaHistoryA;     ///< ping-pong バッファ A
    renderer::ResourceHandle<renderer::RenderTargetTag>   taaHistoryB;     ///< ping-pong バッファ B
    /// @note 各位相の未蓄積色と画素別の履歴有効長。既存の色・深度履歴と同じビュー寿命で保持する。
    renderer::ResourceHandle<renderer::RenderTargetTag>   taaRawHistory[TaaCycleCB::PHASE_COUNT]{};
    renderer::ResourceHandle<renderer::ConstantBufferTag> taaCycleCB; ///< TAA のサンプリング位相の更新に使う定数バッファのハンドル。
    renderer::ResourceHandle<renderer::ShaderTag>         taaShader;       ///< VS+PS
    renderer::ResourceHandle<renderer::PipelineStateTag>  taaPSO; ///< 履歴を用いた時間方向のアンチエイリアスに使うパイプライン状態のハンドル。
    /// @note A→B→A... の ping-pong フラグ。この構造体はフレームごとに作り直されるので、
    /// @note 正本はビュー側 (RenderSystem の ViewRenderTargets) が持ち、ここへは複写して渡す。
    bool                                                  taaFlip = false;
    /// @note モーションブラー。
    renderer::ResourceHandle<renderer::TextureTag>        motionBlurResult;
    renderer::ResourceHandle<renderer::ShaderTag>         motionBlurShader; ///< 速度画像を使ったモーションブラーの合成に使うシェーダーのハンドル。
    /// @note レンズフレア。
    renderer::ResourceHandle<renderer::ShaderTag>         lensFlareShader; ///< 光源のレンズフレア描画に使うシェーダーのハンドル。
    renderer::ResourceHandle<renderer::PipelineStateTag>  lensFlarePSO;    ///< ADDITIVE ブレンド
    /// @note CPU生成32^3 RGBA8 LUT。外部DDSに依存せずCompositeのTexture3D(t22)へ束縛する。
    renderer::ResourceHandle<renderer::TextureTag>        proceduralColorLut;
};

}
