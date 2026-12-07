/// @file    MeshletDrawResources.hpp
/// @brief   静的メッシュレット描画のシェーダーと、メタデータバッファのストリーム状態。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Geometry/MeshletGeometry.hpp>
#include <Graphics/Renderer/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 静的メッシュレット描画が ResourceManager ごとに 1 つ持つシェーダーとメタデータバッファのストリーム状態。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、解放は IGpuResourceOwner のフックで行う。
/// @note シェーダーは使う直前に読み込む (メッシュシェーダー非対応の環境で無駄にコンパイルしないため)。Reset では状態をすべて捨てて読み直す。
/// @note 描画スレッドだけが触る。
struct MeshletDrawResources final : IGpuResourceOwner {
    /// @brief ストリームするメッシュレット・クラスターの 1 メッシュぶんの GPU ページ。
    struct Stream {
        std::weak_ptr<const MeshletClusterData> source; ///< ページの元になったクラスターデータ。失効したらページを返す。
        std::vector<ResourceHandle<StructuredBufferTag>> pages; ///< 解像した深さまでのノードを収めた GPU ページ。
        std::vector<uint32_t> descriptors; ///< 各ページの記述子の添字。
        ResourceHandle<StructuredBufferTag> table; ///< ページの対応表のバッファ。
        uint32_t tableDepth = UINT32_MAX; ///< 対応表を作った時点で常駐させていた深さ。
        uint64_t lastFrame = 0; ///< このストリームを最後に使った描画フレーム。
        size_t nextPage = 0; ///< 次にアップロードするページの添字。
        size_t bytes = 0; ///< このストリームが GPU に確保しているバイト数。
    };

    uint64_t shaderVersion = 0; ///< 読み込んだシェーダーの版。シェーダーが再読み込みされたら取得をやり直す。
    bool gbufferShaderAttempted = false; ///< G-buffer のメッシュシェーダーを読み込もうとしたか。
    bool shadowShaderAttempted = false; ///< 影のメッシュシェーダーを読み込もうとしたか。
    ResourceHandle<ShaderTag> gbufferShader{}; ///< 不透明面の G-buffer への記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> shadowShader{}; ///< 光源から見た深度の記録に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> maskedShadowShader{}; ///< アルファマスクを考慮したシャドウ深度の生成に使うシェーダーのハンドル。
    bool maskedShadowShaderAttempted = false; ///< アルファマスク付きの影のメッシュシェーダーを読み込もうとしたか。
    ResourceHandle<ConstantBufferTag> geometryConstants{}; ///< メッシュレット描画の視点ごとの定数バッファのハンドル。
    ResourceHandle<ConstantBufferTag> windFrame{}; ///< 風の揺れのフレーム定数のバッファのハンドル。
    uint64_t windFrameStamp = UINT64_MAX; ///< windFrame を最後に更新した描画フレーム。
    ResourceHandle<ShaderTag> compactShader{}; ///< 可視クラスターの描画候補の圧縮に使うシェーダーのハンドル。
    ResourceHandle<ShaderTag> resetShader{}; ///< 圧縮の前に引数バッファを初期化するシェーダーのハンドル。
    DynamicRWStructuredBufferPool compactIds{32}; ///< 圧縮した可視クラスターの ID を描画ごとに貸し出すプール。
    DynamicRWStructuredBufferPool compactArguments{1}; ///< 圧縮した描画引数を描画ごとに貸し出すプール。
    std::unordered_map<uint64_t, Stream> streams; ///< クラスターデータの識別値からストリームを引く表。
    size_t streamBytes = 0; ///< 全ストリームが GPU に確保しているバイト数の合計。
    size_t uploadedBytes = 0; ///< このフレームでアップロードしたバイト数。フレームの予算の判定に使う。
    uint64_t streamFrame = UINT64_MAX; ///< ストリームの整理とアップロード予算を最後に更新した描画フレーム。

    /// @brief 作る資源は無い。シェーダーとバッファは描画が使う直前に作る。
    /// @param[in,out] resources 資源の作成先。
    FBZZ_GRAPHICS_API void CreateResources(ResourceManager& resources) override;
    /// @brief ストリームのページ・定数バッファ・プールを返し、状態をすべて既定値へ戻す。何度呼んでも安全。
    /// @param[in,out] resources 資源の返却先。
    FBZZ_GRAPHICS_API void ReleaseResources(ResourceManager& resources) override;
};

} // namespace fbzz::renderer
