/// @file    VolumetricCloudResources.cpp
/// @brief   VolumetricCloudResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/PostProcess/VolumetricCloudResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Core/Logger/Logger.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include "CloudNoiseBake.hpp"
#include <vector>

namespace fbzz::renderer {
void VolumetricCloudResources::CreateResources(ResourceManager& resources)
{
    volumetricCloudShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/VolumetricCloud.hlsl");
    cloudUpscaleShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/CloudUpscale.hlsl");
    volumetricCloudCB = resources.Buffers().CreateConstant(176);
    volumetricCloudPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    // VolumetricCloud.hlsl は scatter.rgb に既に透過率を積分した premultiplied 値を返す。
    // Overdraw 可視化も volumetricCloudPSO を共有するため、雲の合成だけ専用 PSO に分離する。
    volumetricCloudPremultipliedPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::PREMULTIPLIED,
        renderer::DepthMode::DEPTH_OFF
    });

    // ボリューメトリック雲の 3D ノイズ (Shape 128³ + Detail 32³) を CPU 焼きする。
    // タイラブルなので WRAP サンプルで無限に並べられる。リセット後は SRV が無効になるため焼き直す。
    const std::vector<uint8_t> shape  = cloudnoise::BakeShape(128);
    const std::vector<uint8_t> detail = cloudnoise::BakeDetail(32);
    cloudShapeTex  = resources.Textures().Create3D(shape.data(),  128, 128, 128);
    cloudDetailTex = resources.Textures().Create3D(detail.data(),  32,  32,  32);
    FBZZ_LOG_DEBUG("VolumetricCloud: baked tileable 3D noise (shape 128^3, detail 32^3)");
}

void VolumetricCloudResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    volumetricCloudShader = {};
    cloudUpscaleShader = {};
    ReleaseHandle(resources, cloudShapeTex);
    ReleaseHandle(resources, cloudDetailTex);
    ReleaseHandle(resources, volumetricCloudCB);
    ReleaseHandle(resources, volumetricCloudPSO);
    ReleaseHandle(resources, volumetricCloudPremultipliedPSO);
}

void VolumetricCloudResources::Bind(RenderPassHandles& handles) const
{
    handles.volumetricCloudShader = volumetricCloudShader;
    handles.cloudUpscaleShader = cloudUpscaleShader;
    handles.cloudShapeTex = cloudShapeTex;
    handles.cloudDetailTex = cloudDetailTex;
    handles.volumetricCloudCB = volumetricCloudCB;
    handles.volumetricCloudPSO = volumetricCloudPSO;
    handles.volumetricCloudPremultipliedPSO = volumetricCloudPremultipliedPSO;
}

} // namespace fbzz::renderer
