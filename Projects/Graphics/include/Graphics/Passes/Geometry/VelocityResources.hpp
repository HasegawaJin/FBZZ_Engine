/// @file    VelocityResources.hpp
/// @brief   速度バッファを描くパスが使うシェーダーと材質定数。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief 速度バッファを描くパスが使うシェーダーと材質定数。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct VelocityResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> velocityShader{}; ///< 画面上の移動量の記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> velocityInstancedShader{}; ///< インスタンスごとの画面上の移動量の記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> velocitySkinnedShader{}; ///< スキニングした形状の画面上の移動量の記録に使うシェーダーのハンドル。
    /// @note 切り抜き速度の材質定数も Manager ごとに保持し、Reset で失効させる。
    ResourceHandle<ShaderTag> velocityAlphaShader{}; ///< アルファ判定付きの面の移動量の記録に使うシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> velocityMaterialCB{}; ///< 速度パスでの材質設定の転送に使う定数バッファのハンドル。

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
