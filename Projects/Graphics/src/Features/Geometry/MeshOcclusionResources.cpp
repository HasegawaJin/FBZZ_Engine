/// @file    MeshOcclusionResources.cpp
/// @brief   MeshOcclusionResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {
void MeshOcclusionResources::CreateResources(ResourceManager& /*resources*/)
{
    // 遮蔽判定用の資源は使う直前に作るので、ここでは何もしない。
    // 遮蔽用のシェーダー・定数バッファは、使う直前に作る。ここでは何もしない。
}

void MeshOcclusionResources::ReleaseResources(ResourceManager& resources)
{
    // 遮蔽判定で使ったシェーダー・定数バッファ・動的バッファのプールを手放す。
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    opaqueOccluderDepthShader = {};
    ReleaseHandle(resources, opaqueOccluderMaterialCB);
    meshOcclusionShader = {};
    ReleaseHandle(resources, meshOcclusionViewCB);
    meshOcclusionCandidates.ReleaseAll(resources);
    meshOcclusionArguments.ReleaseAll(resources);
}

} // namespace fbzz::renderer
