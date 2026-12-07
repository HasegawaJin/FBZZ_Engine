/// @file    MeshOcclusionResources.hpp
/// @brief   遮蔽用の深度パスと、メッシュの GPU 遮蔽判定が使うシェーダー・定数バッファ・候補バッファ。使う直前に作る。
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

/// @brief 遮蔽用の深度パスと、メッシュの GPU 遮蔽判定が使うシェーダー・定数バッファ・候補バッファ。使う直前に作る。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct MeshOcclusionResources final : IGpuResourceOwner {
    ResourceHandle<ShaderTag> opaqueOccluderDepthShader; ///< 遮蔽物になる不透明面を深度へ描くシェーダー。
    ResourceHandle<ConstantBufferTag> opaqueOccluderMaterialCB; ///< 遮蔽用深度パスで使う材質定数。
    ResourceHandle<ShaderTag> meshOcclusionShader; ///< メッシュの可視性を深度から判定するシェーダー。
    ResourceHandle<ConstantBufferTag> meshOcclusionViewCB; ///< メッシュの遮蔽判定で使うビュー定数。
    DynamicStructuredBufferPool meshOcclusionCandidates{}; ///< メッシュの遮蔽判定の候補を GPU へ渡すバッファを貸し出す。
    DynamicRWStructuredBufferPool meshOcclusionArguments{}; ///< メッシュの遮蔽判定が書き出す描画引数を貸し出す。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
};

} // namespace fbzz::renderer
