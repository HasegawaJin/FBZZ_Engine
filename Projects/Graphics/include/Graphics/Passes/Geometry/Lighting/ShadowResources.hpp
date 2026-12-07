/// @file    ShadowResources.hpp
/// @brief   影 (方向光のカスケード・局所光のアトラス・ライトクッキー・ステンシルボリューム) が使う描画ターゲット・シェーダー・定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/Textures/SizedRenderTarget.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;
struct RenderSettings;

/// @brief 影 (方向光のカスケード・局所光のアトラス・ライトクッキー・ステンシルボリューム) が使う描画ターゲット・シェーダー・定数バッファ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct ShadowResources final : IGpuResourceOwner {
    SizedRenderTarget shadowMapRT{}; ///< 光源から見た深度の記録に使う描画ターゲットとその寸法。
    SizedRenderTarget punctualShadowRT{}; ///< 局所光源のシャドウアトラスと投影の設定に使う描画ターゲットとその寸法。
    SizedRenderTarget lightCookieRT{}; ///< 照明に投影するクッキーの格納に使う描画ターゲットとその寸法。
    ResourceHandle<ShaderTag> cookieBlitShader{}; ///< ライトクッキーのアトラスへの転写に使うシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> cookieBlitCB{}; ///< ライトクッキーのアトラスへの転写に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> shadowShader{}; ///< 光源から見た深度の記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> shadowInstancedShader{}; ///< インスタンスをまとめたシャドウ深度描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> skinnedShadowShader{}; ///< スキニングした形状のシャドウ深度描画に使うシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> shadowCB{}; ///< 光源から見た深度の記録に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> punctualShadowCB{}; ///< 局所光源のシャドウアトラスと投影の設定に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> stencilVolumeShader{}; ///< 閉じた影ボリュームを頂点 ID から作るシェーダー。
    ResourceHandle<PipelineStateTag> stencilCountPso{}; ///< 深度失敗時に表裏を数える状態。
    ResourceHandle<PipelineStateTag> stencilShadePso{}; ///< 影の画素に照明を書いてステンシルを戻す状態。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief 設定の解像度に合わせて影のアトラスとライトクッキーのアトラスを用意する。
    /// @param[in,out] resources 作成先の Manager。
    /// @param[in] settings 影の解像度 (方向光と局所光は別設定) を持つ描画設定。
    /// @note 解像度は «動く» ─ 画質プリセットの適用とエディタの Play / Stop による設定の差し替えで、1 回の試遊につき数回作り直される。
    /// @note 作り直しと解放は SizedRenderTarget に任せる。1 枚で数十 MB あるので、返し忘れると数回の Play で数百 MB 漏れる。
    FBZZ_GRAPHICS_API void Prepare(ResourceManager& resources, const RenderSettings& settings);
    /// @brief 描画パスへ渡す非所有ハンドルを書く。
    /// @param[in,out] handles このビューの描画パスのハンドル。この持ち主が持つ分だけを書く。
    FBZZ_GRAPHICS_API void Bind(RenderPassHandles& handles) const;
};

} // namespace fbzz::renderer
