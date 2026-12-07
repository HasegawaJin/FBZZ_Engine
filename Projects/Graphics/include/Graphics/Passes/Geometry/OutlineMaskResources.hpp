/// @file    OutlineMaskResources.hpp
/// @brief   Editor の選択マスク・選択輪郭と、ランタイム輪郭のオブジェクトマスクが使うシェーダー・PSO・定数バッファ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief Editor の選択マスク・選択輪郭と、ランタイム輪郭のオブジェクトマスクが使うシェーダー・PSO・定数バッファ。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct OutlineMaskResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> selectionMaskShader{}; ///< Editor で選択中の物体のマスク生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> selectionMaskSkinnedShader{}; ///< 選択したスキニング形状のマスク生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> selectionMaskParticleShader{}; ///< 選択した粒子のマスク生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> selectionMaskParticleGpuShader{}; ///< 選択した GPU 粒子のマスク生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> selectionOutlineShader{}; ///< 選択マスクを使った輪郭線の合成に使うシェーダーのハンドル。
    ResourceHandle<PipelineStateTag> selectionMaskPso{}; ///< Editor で選択中の物体のマスク生成に使うパイプライン状態のハンドル。
    ResourceHandle<ConstantBufferTag> outlineCB{}; ///< マスクからの輪郭描画に使う定数バッファのハンドル。
    ResourceHandle<ShaderTag> objectMaskShader{}; ///< ランタイム輪郭用のオブジェクトマスクの生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> objectMaskInstancedShader{}; ///< インスタンス描画時の輪郭マスクの生成に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> objectMaskSkinnedShader{}; ///< スキニングした形状の輪郭マスクの生成に使うシェーダーのハンドル。
    ResourceHandle<ConstantBufferTag> objectMaskCB{}; ///< ランタイム輪郭用のオブジェクトマスクの生成に使う定数バッファのハンドル。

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
