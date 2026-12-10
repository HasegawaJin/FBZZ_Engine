/// @file    SkyResources.hpp
/// @brief   空 (スカイドーム・太陽と月・大気) と、空連動 IBL・BRDF 積分 LUT が使う資源。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <memory>
#include <Graphics/Api.hpp>
#include <Graphics/RHI/Resources/GpuResourceOwner.hpp>
#include <Graphics/RHI/Resources/ResourceHandle.hpp>
#include <Graphics/RHI/Geometry/Mesh.hpp>
#include <Graphics/Frame/Resources/EnvironmentResources.hpp>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 空 (スカイドーム・太陽と月・大気) と、空連動 IBL・BRDF 積分 LUT が使う資源。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct SkyResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> skydomeShader{}; ///< スカイドームの描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> skyCloudCaptureShader{}; ///< 環境マップに含める雲の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> sunMoonShader{}; ///< 天空の太陽と月の描画に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> skydomePSO{}; ///< スカイドームの描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> sunMoonPSO{}; ///< 天空の太陽と月の描画に使うパイプライン状態のハンドル。
    std::unique_ptr<Mesh> skydomeMesh; ///< スカイドームの球メッシュ。
    EnvironmentResources environmentResources{}; ///< 空連動 IBL のベイク結果と dirty の状態。全ビューで 1 つを共有する。
    ResourceHandle<RenderTargetTag> skyEnvCubeRT{}; ///< 空の各方向のキューブマップへの描画に使う描画ターゲットのハンドル。
    ResourceHandle<ConstantBufferTag> skyCaptureFrameCB{}; ///< 環境光を撮影する視点の指定に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> atmCB{}; ///< 大気散乱の評価に使う定数バッファのハンドル。
    ResourceHandle<TextureTag> iblBrdfLut{}; ///< 環境照明の BRDF 積分 LUT (512x512)。解像度・シーンが変わっても内容は変わらず、IBLBakePass だけが書き込む。
    ResourceHandle<ShaderTag> iblBrdfBakeShader{}; ///< 環境照明の BRDF 積分 LUT の生成に使うシェーダーのハンドル。
    /// @note 記録に成功した LUT だけを焼き済みとして扱う。
    ResourceHandle<TextureTag> bakedBrdfTarget{}; ///< 記録に成功した BRDF LUT。成功した LUT だけを焼き済みとして扱う。

    /// @return スカイドームを描くシェーダーと球メッシュ (頂点・インデックス) がそろっているか。
    [[nodiscard]] bool HasSkydome() const
    {
        return skydomeShader.IsValid() && skydomeMesh && skydomeMesh->vertexBuffer.IsValid()
            && skydomeMesh->indexBuffer.IsValid();
    }

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
};

} // namespace fbzz::renderer
