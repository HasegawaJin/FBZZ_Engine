/// @file    ProbeCaptureResources.hpp
/// @brief   反射プローブ・面撮影・ライトプローブの焼きが使う共有のシェーダーと定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief 反射プローブ・面撮影・ライトプローブの焼きが使う共有のシェーダーと定数バッファ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct ProbeCaptureResources final : IGpuResourceOwner {
    /// @note DynamicScene 捕捉は主カメラの前フレーム atlas を読まず、現在の光源だけを独立して束縛する。
    ResourceHandle<ConstantBufferTag> reflectionProbeCaptureShadowCB{}; ///< 反射プローブの撮影時の影の設定に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> reflectionProbeCapturePunctualCB{}; ///< 反射プローブの撮影時の局所光源の設定に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> surfaceCaptureAdvancedCB{}; ///< 鏡などの面撮影の材質が読む描画効果の設定に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> lightProbeProjectCS{}; ///< キャプチャ結果の照明プローブへの投影に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> lightProbeProjectCB{}; ///< キャプチャ結果の照明プローブへの投影に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> lightProbeCaptureFrameCB{}; ///< 照明プローブのベイク視点の指定に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> lightProbeCaptureAdvancedCB{}; ///< 照明プローブのベイク時の描画効果の設定に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> lightProbeDilateCS{}; ///< 照明プローブの値の近傍への拡張に使うコンピュートシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> lightProbeDilateCB{}; ///< 照明プローブの値の近傍への拡張に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> lightProbeFacingShader{}; ///< 照明プローブから見た面の向きの計測に使うシェーダーのハンドル。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief 描画パスへ渡す非所有ハンドルを書く。
    /// @param[in,out] handles このビューの描画パスのハンドル。この持ち主が持つ分だけを書く。
    FBZZ_GRAPHICS_API void Bind(RenderPassHandles& handles) const;
};

} // namespace fbzz::renderer
