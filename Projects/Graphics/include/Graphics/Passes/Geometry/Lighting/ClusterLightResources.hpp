/// @file    ClusterLightResources.hpp
/// @brief   クラスターライトカリング (Forward+ / Deferred+) が使うシェーダー・定数バッファ・光源バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief クラスターライトカリング (Forward+ / Deferred+) が使うシェーダー・定数バッファ・光源バッファ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct ClusterLightResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> clusterCullCS{}; ///< クラスターごとの局所光源の選別に使うコンピュートシェーダーのハンドル。
    DynamicStructuredBufferPool punctualLightPool{}; ///< 局所光源の配列を描画ごとに貸し出すバッファプール。
    ResourceHandle<StructuredBufferTag> clusterIndexBuffer{}; ///< クラスターごとの光源インデックスを GPU が書く固定長バッファ。
    ResourceHandle<ConstantBufferTag> clusterCB{}; ///< クラスター照明のタイル・深度分割に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> clusterLinearCB{}; ///< 線形の深度分割を使うクラスター照明に使う定数バッファのハンドル。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief 描画パスへ渡す非所有ハンドルを書く。
    /// @param[in,out] resources 光源バッファの貸し出し元。
    /// @param[in,out] handles このビューの描画パスのハンドル。この持ち主が持つ分だけを書く。
    FBZZ_GRAPHICS_API void Bind(ResourceManager& resources, RenderPassHandles& handles);
};

} // namespace fbzz::renderer
