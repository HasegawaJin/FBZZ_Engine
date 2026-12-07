/// @file    TerrainGpuResources.cpp
/// @brief   TerrainGpuResources の実体の取得、シェーダーの遅延読み込み、資源の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "TerrainGpuResources.hpp"
#include "TerrainMeshletView.hpp"
#include <Graphics/Renderer/Resources/ResourceLifetime.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Renderer/Shaders/IShader.hpp>
#include <array>

namespace fbzz::renderer {

TerrainGpuResources& TerrainGpuResources::Get(ResourceManager& resources)
{
    return resources.Lifetime().AcquireOwnedSystem<TerrainGpuResources>();
}

ResourceHandle<ShaderTag> TerrainGpuResources::GpuShader(ResourceManager& resources, TerrainShaderVariant variant)
{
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
    auto& handle = Get(resources).m_meshletConstants;
    if (!resources.Get(handle)) {
        handle = resources.Buffers().CreateConstant(sizeof(TerrainMeshletConstants));
    }
    return handle;
}

GpuGeometrySelection& TerrainGpuResources::Selection(ResourceManager& resources)
{
    return Get(resources).m_selection;
}

void TerrainGpuResources::ReleaseResources(ResourceManager& resources)
{
    resources.Release(m_meshletConstants);
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    m_shaders = {};
    m_meshletShaders = {};
    m_meshletConstants = {};
}

} // namespace fbzz::renderer
