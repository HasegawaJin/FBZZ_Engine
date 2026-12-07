/// @file    CommonRenderResources.hpp
/// @brief   複数の機能が共有するフレーム共通の定数バッファ・既定の PSO・全画面コピーのシェーダーと、描画拡張の共有状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Pipeline/Resources/RenderExtensionState.hpp>

namespace fbzz::renderer {

class ResourceManager;
struct RenderPassHandles;

/// @brief 複数の機能が共有するフレーム共通の定数バッファ・既定の PSO・全画面コピーのシェーダーと、描画拡張の共有状態。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、作成・解放は IGpuResourceOwner のフックで行う。
/// @note Reset では ReleaseResources で全ハンドルを返して空に戻し、Manager の全資源破棄の後に CreateResources が作り直す。
/// @note 描画スレッドだけが触る。ビューごとの状態は持たず、ビューをまたいで共有する資源だけを持つ。
struct CommonRenderResources final : IGpuResourceOwner {
    /// @note 描画拡張 (IRenderExtension) がビューをまたいで預ける状態 (幾何キャッシュ・拡張のシェーダー・PSO など)。
    RenderExtensionState extensionState; ///< 描画拡張 (IRenderExtension) がビューをまたいで預ける状態 (幾何キャッシュ・拡張のシェーダー・PSO など)。
    ResourceHandle<ConstantBufferTag> frameCB{}; ///< ビューとカメラのフレーム定数の転送に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> objectCB{}; ///< オブジェクトごとの変換と描画設定の転送に使う定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> lightCB{}; ///< 光源情報の転送に使う定数バッファのハンドル。
    ResourceHandle<PipelineStateTag> defaultPSO{}; ///< 通常のラスタ描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> wireframePSO{}; ///< ワイヤーフレーム描画に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> postprocPSO{}; ///< ポストプロセスによる画面効果の合成に使うパイプライン状態のハンドル。
    ResourceHandle<PipelineStateTag> causticsPSO{}; ///< 水面を通過する集光模様の描画に使うパイプライン状態のハンドル。
    ResourceHandle<ShaderTag> copyColorShader{}; ///< 描画済みのカラー画像の転送に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> depthCopyShader{}; ///< 後続パスが参照する深度のコピーに使うシェーダーのハンドル。

    /// @brief この持ち主が必要とする GPU 資源を作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief この持ち主が持つ GPU 資源とハンドルをすべて返し、空に戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
    /// @brief フレーム共通資源の点検と、リセット後の最初のフレームかの判定を行う。
    /// @param[in,out] resources GPU 資源のリーク監視に使う Manager。
    /// @return 作成または Reset による作り直しの後、最初に呼ばれたときだけ true。呼び出し側はフレームをまたぐ他のキャッシュを捨てる。
    /// @note GPU 資源が «増え続けていないか» をフレーム単位で見張る。描画は 1 フレームに 1 度だけ通る。
    FBZZ_GRAPHICS_API bool PrepareFrame(ResourceManager& resources);
    /// @brief 描画パスへ渡す非所有ハンドルを書く。
    /// @param[in,out] handles このビューの描画パスのハンドル。この持ち主が持つ分だけを書く。
    FBZZ_GRAPHICS_API void Bind(RenderPassHandles& handles) const;

private:
    bool m_recreated = false; ///< CreateResources の後、PrepareFrame がまだ報告していないか。
};

} // namespace fbzz::renderer
