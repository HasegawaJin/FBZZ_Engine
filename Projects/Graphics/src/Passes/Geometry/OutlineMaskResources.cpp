/// @file    OutlineMaskResources.cpp
/// @brief   OutlineMaskResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/SelectionConstantsCB.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {
void OutlineMaskResources::CreateResources(ResourceManager& resources)
{
    selectionMaskShader = resources.Shaders().Load("Assets/Shaders/Debug/SelectionMask.hlsl");
    selectionMaskSkinnedShader = resources.Shaders().Load("Assets/Shaders/Debug/SelectionMaskSkinnedMesh.hlsl");
    selectionMaskParticleShader = resources.Shaders().Load("Assets/Shaders/Debug/SelectionMaskParticle.hlsl");
    selectionMaskParticleGpuShader = resources.Shaders().Load("Assets/Shaders/Debug/SelectionMaskParticleGPU.hlsl");
    selectionOutlineShader = resources.Shaders().Load("Assets/Shaders/PostProcess/Outline/SelectionOutline.hlsl");
    objectMaskShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Mask/ObjectMask.hlsl");
    // 束ねたシルエット用の変種。@see Docs/design/gpu-instancing.md
    objectMaskInstancedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Mask/ObjectMaskInstanced.hlsl");
    objectMaskSkinnedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Mask/ObjectMaskSkinned.hlsl");
    outlineCB = resources.Buffers().CreateConstant(sizeof(OutlineCB));
    objectMaskCB = resources.Buffers().CreateConstant(sizeof(ObjectMaskCB));
    selectionMaskPso = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
}

void OutlineMaskResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    selectionMaskShader = {};
    selectionMaskSkinnedShader = {};
    selectionMaskParticleShader = {};
    selectionMaskParticleGpuShader = {};
    selectionOutlineShader = {};
    ReleaseHandle(resources, selectionMaskPso);
    ReleaseHandle(resources, outlineCB);
    objectMaskShader = {};
    objectMaskInstancedShader = {};
    objectMaskSkinnedShader = {};
    ReleaseHandle(resources, objectMaskCB);
}

void OutlineMaskResources::Bind(RenderPassHandles& handles) const
{
    handles.selectionMaskShader = selectionMaskShader;
    handles.selectionMaskSkinnedShader = selectionMaskSkinnedShader;
    handles.selectionMaskParticleShader = selectionMaskParticleShader;
    handles.selectionMaskParticleGpuShader = selectionMaskParticleGpuShader;
    handles.selectionOutlineShader = selectionOutlineShader;
    handles.selectionMaskPSO = selectionMaskPso;
    handles.outlineCB = outlineCB;
    handles.objectMaskShader = objectMaskShader;
    handles.objectMaskInstancedShader = objectMaskInstancedShader;
    handles.objectMaskSkinnedShader = objectMaskSkinnedShader;
    handles.objectMaskCB = objectMaskCB;
}

} // namespace fbzz::renderer
