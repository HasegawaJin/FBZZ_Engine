/// @file    FroxelFogResources.cpp
/// @brief   FroxelFogResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Constants/FroxelFogConstantsCB.hpp>

namespace fbzz::renderer {
void FroxelFogResources::CreateResources(ResourceManager& resources)
{
    // フロクセル霧の CS。ボリューム本体はビュー単位なので、下の per-view ブロックで確保する。
    froxelInjectCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/FroxelInject.cs.hlsl");
    froxelIntegrateCS = resources.Shaders().Load("Assets/Shaders/PostProcess/Cloud/FroxelIntegrate.cs.hlsl");
    froxelFogCB = resources.Buffers().CreateConstant(sizeof(FroxelFogCB));
}

void FroxelFogResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    froxelInjectCS = {};
    froxelIntegrateCS = {};
    ReleaseHandle(resources, froxelFogCB);
}

void FroxelFogResources::Bind(RenderPassHandles& handles) const
{
    handles.froxelInjectCS = froxelInjectCS;
    handles.froxelIntegrateCS = froxelIntegrateCS;
    handles.froxelFogCB = froxelFogCB;
}

} // namespace fbzz::renderer
