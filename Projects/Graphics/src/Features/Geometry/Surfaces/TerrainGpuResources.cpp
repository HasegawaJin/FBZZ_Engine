/// @file    TerrainGpuResources.cpp
/// @brief   TerrainGpuResources の実体の取得、シェーダーの遅延読み込み、資源の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainGpuResources.hpp"
#include "TerrainMeshletView.hpp"
#include <Graphics/RHI/Resources/ResourceLifetime.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/RHI/Shaders/IShader.hpp>
#include <array>

namespace fbzz::renderer {

TerrainGpuResources& TerrainGpuResources::Get(ResourceManager& resources)
{
    // ResourceManager ごとに 1 つだけ作られる、地形の GPU 資源の持ち主を取り出す。
    return resources.Lifetime().AcquireOwnedSystem<TerrainGpuResources>();
}

ResourceHandle<ShaderTag> TerrainGpuResources::GpuShader(ResourceManager& resources, TerrainShaderVariant variant)
{
    // GPU が描く地形 (GPU で LOD を選ぶ方式) のシェーダーを返す。用途は色・GBuffer・影の 3 種類で、無ければここで読み込む。
    constexpr std::array<const char*, 3> paths{
        "Assets/Shaders/Terrain/TerrainGpu.hlsl", "Assets/Shaders/Terrain/TerrainGpuGBuffer.hlsl",
        "Assets/Shaders/Terrain/TerrainGpuShadow.hlsl"};
    const size_t mode = static_cast<size_t>(variant);
    auto& handle = Get(resources).m_shaders[mode];
    if (!resources.Get(handle)) {
        handle = resources.Shaders().Load(paths[mode]);
    }
    return handle;
}

ResourceHandle<ShaderTag> TerrainGpuResources::MeshletShader(ResourceManager& resources, TerrainShaderVariant variant)
{
    // メッシュシェーダー (メッシュレットという小さな塊単位で処理する描画経路) の地形用シェーダーを返す。読み込んだ物がメッシュシェーダーでなければ、空のハンドルを返す。
    constexpr std::array<const char*, 3> paths{
        "Assets/Shaders/Terrain/TerrainMesh.ms.hlsl", "Assets/Shaders/Terrain/TerrainGBufferMesh.ms.hlsl",
        "Assets/Shaders/Terrain/TerrainShadowMesh.ms.hlsl"};
    const size_t mode = static_cast<size_t>(variant);
    auto& handle = Get(resources).m_meshletShaders[mode];
    if (!resources.Get(handle)) {
        handle = resources.Shaders().Load(paths[mode]);
    }
    const auto* shader = resources.Get(handle);
    return shader && shader->IsMeshShader() ? handle : ResourceHandle<ShaderTag>{};
}

ResourceHandle<ConstantBufferTag> TerrainGpuResources::EnsureMeshletConstants(ResourceManager& resources)
{
    // メッシュレット描画の定数バッファを、無ければ作って返す。
    auto& handle = Get(resources).m_meshletConstants;
    if (!resources.Get(handle)) {
        handle = resources.Buffers().CreateConstant(sizeof(TerrainMeshletConstants));
    }
    return handle;
}

GpuGeometrySelection& TerrainGpuResources::Selection(ResourceManager& resources)
{
    // GPU で地形の LOD と視錐台カリングを行う処理の窓口を返す。
    return Get(resources).m_selection;
}

void TerrainGpuResources::ReleaseResources(ResourceManager& resources)
{
    // 定数バッファを返し、シェーダーのハンドルを捨てる。
    resources.Release(m_meshletConstants);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    m_shaders = {};
    m_meshletShaders = {};
    m_meshletConstants = {};
}

} // namespace fbzz::renderer
