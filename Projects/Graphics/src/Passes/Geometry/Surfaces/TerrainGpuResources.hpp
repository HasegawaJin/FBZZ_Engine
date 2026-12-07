/// @file    TerrainGpuResources.hpp
/// @brief   地形の GPU 駆動描画 (GPU 選択・メッシュシェーダー) が ResourceManager ごとに持つ資源の持ち主。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#pragma once
#include <Graphics/Renderer/Resources/GpuResourceOwner.hpp>
#include <Graphics/Renderer/Resources/ResourceHandle.hpp>
#include <Graphics/Renderer/Visibility/GpuGeometrySelection.hpp>
#include <array>
#include <cstddef>

namespace fbzz::renderer {

class ResourceManager;

/// @brief 地形の GPU 駆動描画が使うシェーダーの用途。色・GBuffer・影は描き先が違うだけで、描画の手順は同じ。
enum class TerrainShaderVariant {
    COLOR,   ///< Forward で HDR へ直接ライティング結果を描く。
    GBUFFER, ///< GBuffer へ書く。
    SHADOW,  ///< 影のアトラスへ深度を書く。
};

/// @brief 地形の GPU 駆動描画が ResourceManager ごとに 1 つ持つ資源。
/// @note 寿命は ResourceLifetime::AcquireOwnedSystem が管理し、解放は IGpuResourceOwner のフックで行う。
/// @note シェーダーは使う直前に読み込む (メッシュシェーダー非対応の環境で無駄にコンパイルしないため)。Reset ではハンドルを捨てて読み直す。
/// @note 静的メンバー関数は ResourceManager が持つ唯一の実体を引いて使う。
class TerrainGpuResources final : public IGpuResourceOwner {
public:
    /// @brief ResourceManager が持つ地形の GPU 駆動資源の実体を返す。無ければ作る。
    /// @param[in,out] resources 実体の持ち主。
    [[nodiscard]] static TerrainGpuResources& Get(ResourceManager& resources);

    /// @brief GPU 間接描画経路のシェーダーを返す。未読み込みなら読み込む。
    /// @param[in,out] resources シェーダーの読み込み先。
    /// @param[in] variant 色・GBuffer・影のどのシェーダーか。
    /// @return シェーダーのハンドル。読み込みに失敗した場合は無効なハンドルのことがある。
    [[nodiscard]] static ResourceHandle<ShaderTag> GpuShader(ResourceManager& resources, TerrainShaderVariant variant);

    /// @brief メッシュシェーダー経路のシェーダーを返す。未読み込みなら読み込む。
    /// @param[in,out] resources シェーダーの読み込み先。
    /// @param[in] variant 色・GBuffer・影のどのシェーダーか。
    /// @return メッシュシェーダーとして読めたシェーダーのハンドル。そうでなければ無効なハンドル。
    [[nodiscard]] static ResourceHandle<ShaderTag> MeshletShader(ResourceManager& resources, TerrainShaderVariant variant);

    /// @brief メッシュレット描画の視点ごとの定数バッファを返す。未作成なら作る。
    /// @param[in,out] resources バッファの作成先。
    /// @return 定数バッファのハンドル。作成に失敗した場合は無効なハンドル。
    [[nodiscard]] static ResourceHandle<ConstantBufferTag> EnsureMeshletConstants(ResourceManager& resources);

    /// @brief 地形の LOD と視錐台による GPU 選択サービスを返す。
    /// @param[in,out] resources 実体の持ち主。
    [[nodiscard]] static GpuGeometrySelection& Selection(ResourceManager& resources);

    void CreateResources(ResourceManager& /*resources*/) override {}
    void ReleaseResources(ResourceManager& resources) override;

private:
    GpuGeometrySelection m_selection; ///< 地形の LOD と視錐台による GPU 選択。自身が持ち主として登録され、Reset の通知で資源を返す。
    std::array<ResourceHandle<ShaderTag>, 3> m_shaders{}; ///< GPU 駆動の色・GBuffer・影のシェーダー。TerrainShaderVariant で引く。
    std::array<ResourceHandle<ShaderTag>, 3> m_meshletShaders{}; ///< メッシュシェーダー経路の色・GBuffer・影のシェーダー。TerrainShaderVariant で引く。
    ResourceHandle<ConstantBufferTag> m_meshletConstants; ///< メッシュレット描画の視点ごとの定数。
};

} // namespace fbzz::renderer
