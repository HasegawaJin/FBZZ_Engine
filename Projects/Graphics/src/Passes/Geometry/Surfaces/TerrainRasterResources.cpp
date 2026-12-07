/// @file    TerrainRasterResources.cpp
/// @brief   TerrainRasterResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

namespace fbzz::renderer {
void TerrainRasterResources::CreateResources(ResourceManager& /*resources*/)
{
    // 地形のシェーダー・PSO・定数バッファは、パスの要求と描画が使う直前に作る。ここでは何もしない。
}

void TerrainRasterResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    terrainShader = {};
    terrainGBufferShader = {};
    terrainDepthShader = {};
    ReleaseHandle(resources, terrainPSO);
    ReleaseHandle(resources, terrainWireframePSO);
    ReleaseHandle(resources, terrainCameraCB);
    ReleaseHandle(resources, terrainObjectCB);
}

} // namespace fbzz::renderer
