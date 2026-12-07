/// @file    DeferredResources.hpp
/// @brief   G-buffer・Deferred ライティング・直接ライトマップが使うシェーダーと定数・PSO。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <cstdint>
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Resources/OwnedResource.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @note 同じ受光メッシュに束縛できるライトの上限。
inline constexpr uint32_t DIRECT_LIGHTMAP_MAX_TILES = 64;

/// @brief G-buffer・Deferred ライティング・直接ライトマップが使うシェーダーと定数・PSO。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct DeferredResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> gbufferShader{}; ///< 不透明面の G-buffer への記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> gbufferInstancedShader{}; ///< インスタンスをまとめた G-buffer 描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> gbufferSkinnedShader{}; ///< スキニングした形状の G-buffer 描画に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> deferredLightingShader{}; ///< G-buffer に記録した面のライティングに使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> directLightmapShader{}; ///< 静的メッシュ表面で照度を置換するシェーダー。
    OwnedResource<ConstantBufferTag> directLightmapTileConstants; ///< 受光面が参照するライトとアトラスタイルの対応。
    OwnedResource<PipelineStateTag> directLightmapTwoSided; ///< 両面材質の表面が使う加算描画状態。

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
