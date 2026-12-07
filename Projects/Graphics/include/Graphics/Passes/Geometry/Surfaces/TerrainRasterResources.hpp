/// @file    TerrainRasterResources.hpp
/// @brief   地形パッチのラスタ描画 (色・G-buffer・深度) が使うシェーダー・PSO・定数バッファ。使う直前に作る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief 地形パッチのラスタ描画 (色・G-buffer・深度) が使うシェーダー・PSO・定数バッファ。使う直前に作る。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct TerrainRasterResources final : IGpuResourceOwner {
    /// @note 地形の描画資源は Manager ごとに所有し、Reset で他の共有資源と共に失効させる。
    ResourceHandle<ShaderTag> terrainShader{}; ///< 地形パッチの描画に使うシェーダーのハンドル。
    /// @note 地形の描画資源は Manager ごとに所有し、Reset で他の共有資源と共に失効させる。
    ResourceHandle<ShaderTag> terrainGBufferShader{}; ///< 地形パッチの描画に使うシェーダーのハンドル。
    /// @note 地形の描画資源は Manager ごとに所有し、Reset で他の共有資源と共に失効させる。
    ResourceHandle<ShaderTag> terrainDepthShader{}; ///< 地形パッチの描画に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> terrainPSO{}; ///< 地形パッチの描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> terrainWireframePSO{}; ///< 地形パッチの描画に使うパイプライン状態のハンドル。
    ResourceHandle<ConstantBufferTag> terrainCameraCB{}; ///< 地形描画で使うカメラ情報の転送に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> terrainObjectCB{}; ///< 地形描画で使うカメラ情報の転送に使う定数バッファのハンドル。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
};

} // namespace fbzz::renderer
