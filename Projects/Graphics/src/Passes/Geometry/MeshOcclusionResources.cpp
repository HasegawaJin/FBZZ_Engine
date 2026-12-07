/// @file    MeshOcclusionResources.cpp
/// @brief   MeshOcclusionResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/MeshOcclusionResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>

namespace fbzz::renderer {
void MeshOcclusionResources::CreateResources(ResourceManager& /*resources*/)
{
    // 遮蔽用のシェーダー・定数バッファは、使う直前に作る。ここでは何もしない。
}

void MeshOcclusionResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    opaqueOccluderDepthShader = {};
    ReleaseHandle(resources, opaqueOccluderMaterialCB);
    meshOcclusionShader = {};
    ReleaseHandle(resources, meshOcclusionViewCB);
    meshOcclusionCandidates.ReleaseAll(resources);
    meshOcclusionArguments.ReleaseAll(resources);
}

} // namespace fbzz::renderer
