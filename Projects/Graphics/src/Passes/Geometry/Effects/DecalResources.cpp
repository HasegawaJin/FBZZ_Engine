/// @file    DecalResources.cpp
/// @brief   DecalResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Effects/DecalResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/DecalConstantsCB.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {
void DecalResources::CreateResources(ResourceManager& resources)
{
    decalShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/Decal.hlsl");
    decalMaskShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/DecalMask.hlsl");
    decalMaskSkinnedShader = resources.Shaders().Load("Assets/Shaders/Material/Decal/DecalMaskSkinned.hlsl");
    decalCB = resources.Buffers().CreateConstant(sizeof(DecalCB));
    decalMaterialCB = resources.Buffers().CreateConstant(sizeof(DecalMaterialCB));
    decalReceiverCB = resources.Buffers().CreateConstant(sizeof(DecalReceiverCB));
    decalPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
    decalMaskPso = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_OFF
    });
}

void DecalResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    decalShader = {};
    decalMaskShader = {};
    decalMaskSkinnedShader = {};
    ReleaseHandle(resources, decalPSO);
    ReleaseHandle(resources, decalMaskPso);
    ReleaseHandle(resources, decalCB);
    ReleaseHandle(resources, decalMaterialCB);
    ReleaseHandle(resources, decalReceiverCB);
}

void DecalResources::Bind(RenderPassHandles& handles) const
{
    handles.decalShader = decalShader;
    handles.decalMaskShader = decalMaskShader;
    handles.decalMaskSkinnedShader = decalMaskSkinnedShader;
    handles.decalPSO = decalPSO;
    handles.decalMaskPSO = decalMaskPso;
    handles.decalCB = decalCB;
    handles.decalMaterialCB = decalMaterialCB;
    handles.decalReceiverCB = decalReceiverCB;
}

} // namespace fbzz::renderer
