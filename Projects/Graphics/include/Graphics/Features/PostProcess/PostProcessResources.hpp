/// @file    PostProcessResources.hpp
/// @brief   ポストプロセス (合成・AO・Bloom・AA・SSR・露出・レンズフレア・LUT カラーグレーディングなど) のシェーダー・PSO・定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <cstdint>

namespace fbzz::renderer {

class ResourceManager;
struct RenderSettings;

/// @brief ポストプロセス (合成・AO・Bloom・AA・SSR・露出・レンズフレア・LUT カラーグレーディングなど) のシェーダー・PSO・定数バッファ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct PostProcessResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> compositeShader{}; ///< 描画済みの各画像の最終合成に使うシェーダーのハンドル。水域を重ねる計算を省いた版。
    ResourceHandle<ShaderTag> compositeWaterShader{}; ///< 水域を重ねるビューで、compositeShader の代わりに使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> ssaoShader{}; ///< 画面深度からの環境遮蔽の算出に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> ssaoBlurShader{}; ///< 画面空間の環境遮蔽の平滑化に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> bloomDownShader{}; ///< 高輝度成分の縮小と Bloom のミップ生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> bloomUpShader{}; ///< 小さいミップからの Bloom の合成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> customComposeShader{}; ///< カスタム効果の画像合成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> fxaaShader{}; ///< 画面空間の輪郭に対する FXAA 処理に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> upscaleShader{}; ///< 描画した画像の出力解像度への拡大に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> downscaleShader{}; ///< 描画結果の縮小に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> gtaoShader{}; ///< 画面深度からの GTAO の算出に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> gtaoBlurShader{}; ///< GTAO で求めた遮蔽量の平滑化に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> ssrShader{}; ///< スクリーン空間での反射の計算に使うシェーダーのハンドル。水域とライトプローブの計算を省いた版。
    ResourceHandle<ShaderTag> ssrMediumShader{}; ///< 水域かライトプローブがあるビューで、ssrShader の代わりに使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> ssrResolveShader{}; ///< スクリーン空間の反射結果の解決に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> volumetricShader{}; ///< ビューに沿った体積光の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> contactShadowShader{}; ///< 深度を使ったスクリーン空間の接触影の計算に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> taaShader{}; ///< 履歴を用いた時間方向のアンチエイリアスに使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> taaPSO{}; ///< 履歴を用いた時間方向のアンチエイリアスに使うパイプライン状態のハンドル。
    ResourceHandle<ShaderTag> motionBlurShader{}; ///< 速度画像を使ったモーションブラーの合成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> lensFlareShader{}; ///< 光源のレンズフレア描画に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> lensFlarePSO{}; ///< 光源のレンズフレア描画に使うパイプライン状態のハンドル。
    ResourceHandle<ShaderTag> exposureHistogramCS{}; ///< 自動露出用の輝度ヒストグラムの集計に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ShaderTag> exposureAverageCS{}; ///< 輝度の集計からの露出算出に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> exposureCB{}; ///< 自動露出の算出に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> postprocCB{}; ///< ポストプロセスによる画面効果の合成に使う定数バッファのハンドル。
    ResourceHandle<PipelineStateTag> customPassPSO[4]{}; ///< ユーザー定義のポスト処理に使うパイプライン状態のハンドル。
    ResourceHandle<TextureTag> proceduralColorLut{}; ///< LUT カラーグレーディングの設定から手続き生成した 3D LUT。
    uint64_t proceduralColorLutHash{}; ///< proceduralColorLut を作った設定のハッシュ。設定が変わったら作り直す。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief LUT カラーグレーディングの設定に合わせて手続き生成の 3D LUT を用意する。
    /// @param[in,out] resources 作成先の Manager。
    /// @param[in] settings LUT カラーグレーディングの設定を持つ描画設定。
    /// @note 無効な設定では何もしない。設定のハッシュが変わったときだけ作り直す。
    FBZZ_GRAPHICS_API void Prepare(ResourceManager& resources, const RenderSettings& settings);
};

} // namespace fbzz::renderer
