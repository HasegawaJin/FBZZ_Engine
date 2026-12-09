/// @file    OutlineMaskResources.cpp
/// @brief   OutlineMaskResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {
void OutlineMaskResources::CreateResources(ResourceManager& resources)
{
    // 選択の輪郭 (Selection Outline) とオブジェクトマスクに使うシェーダー・定数バッファ・PSO を作る。描画システムの初期化時に 1 回呼ばれる。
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
    // 選択マスク用の PSO。不透明で、深度テストを有効にして描く。手前の物に隠れた部分を塗らないため。
    selectionMaskPso = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::OPAQUE_BLEND,
        renderer::DepthMode::DEPTH_ON
    });
}

void OutlineMaskResources::ReleaseResources(ResourceManager& resources)
{
    // 作った資源を手放す。描画システムの終了時やデバイス再作成の前に呼ばれる。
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
    // 描画パスが使う共有のハンドル表へ、輪郭・オブジェクトマスク用の資源を渡す。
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
