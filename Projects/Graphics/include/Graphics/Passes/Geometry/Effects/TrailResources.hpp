/// @file    TrailResources.hpp
/// @brief   軌跡 (点列・メッシュ・スキニングメッシュ) の描画に使うシェーダーと PSO。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief 軌跡 (点列・メッシュ・スキニングメッシュ) の描画に使うシェーダーと PSO。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct TrailResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> trailShader{}; ///< 連続する点列からなる軌跡の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> meshTrailShader{}; ///< メッシュを用いた軌跡の描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> skinnedMeshTrailShader{}; ///< スキニングしたメッシュ軌跡の描画に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> trailPSO{}; ///< 連続する点列からなる軌跡の描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> meshTrailPSO{}; ///< メッシュを用いた軌跡の描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> meshTrailDoubleSidedPSO{}; ///< 両面を表示するメッシュ軌跡の描画に使うパイプライン状態のハンドル。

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
