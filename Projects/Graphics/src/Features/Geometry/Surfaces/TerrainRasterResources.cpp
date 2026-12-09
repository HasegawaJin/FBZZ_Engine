/// @file    TerrainRasterResources.cpp
/// @brief   TerrainRasterResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Surfaces/TerrainRasterResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {
void TerrainRasterResources::CreateResources(ResourceManager& /*resources*/)
{
    // 地形 (高さの情報から作る広い地面) を描く資源は、描画の直前に作るので、ここでは何もしない。
    // 地形のシェーダー・PSO・定数バッファは、パスの要求と描画が使う直前に作る。ここでは何もしない。
}

void TerrainRasterResources::ReleaseResources(ResourceManager& resources)
{
    // 地形の描画に使ったシェーダー・PSO・定数バッファを手放す。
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
