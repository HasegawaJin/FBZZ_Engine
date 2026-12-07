/// @file    MeshletDrawResources.cpp
/// @brief   MeshletDrawResources の解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/Geometry/MeshletDrawResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

void MeshletDrawResources::CreateResources(ResourceManager& /*resources*/)
{
    // シェーダーとバッファは、メッシュレット描画が使う直前に作る。ここでは何もしない。
}

void MeshletDrawResources::ReleaseResources(ResourceManager& resources)
{
    // ストリームが持つページと対応表を返す。
    for (auto& entry : streams) {
        for (auto& page : entry.second.pages) {
            ReleaseHandle(resources, page);
        }
        ReleaseHandle(resources, entry.second.table);
    }
    streams.clear();
    streamBytes = 0;
    uploadedBytes = 0;
    streamFrame = UINT64_MAX;

    ReleaseHandle(resources, geometryConstants);
    ReleaseHandle(resources, windFrame);
    windFrameStamp = UINT64_MAX;
    compactIds.ReleaseAll(resources);
    compactArguments.ReleaseAll(resources);

    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てて読み直しを許す。
    shaderVersion = 0;
    gbufferShader = {};
    shadowShader = {};
    maskedShadowShader = {};
    compactShader = {};
    resetShader = {};
    gbufferShaderAttempted = false;
    shadowShaderAttempted = false;
    maskedShadowShaderAttempted = false;
}

} // namespace fbzz::renderer
