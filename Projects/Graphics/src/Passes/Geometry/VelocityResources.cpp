/// @file    VelocityResources.cpp
/// @brief   VelocityResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/VelocityResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>

namespace fbzz::renderer {
void VelocityResources::CreateResources(ResourceManager& resources)
{
    velocityShader = resources.Shaders().Load("Assets/Shaders/Motion/Velocity.hlsl");
    // 束ねた物体の速度用の変種。@see Docs/design/gpu-instancing.md
    velocityInstancedShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocityInstanced.hlsl");
    velocitySkinnedShader = resources.Shaders().Load("Assets/Shaders/Motion/VelocitySkinned.hlsl");
}

void VelocityResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    velocityShader = {};
    velocityInstancedShader = {};
    velocitySkinnedShader = {};
    velocityAlphaShader = {};
    ReleaseHandle(resources, velocityMaterialCB);
}

void VelocityResources::Bind(RenderPassHandles& handles) const
{
    handles.velocityShader = velocityShader;
    handles.velocityInstancedShader = velocityInstancedShader;
    handles.velocitySkinnedShader = velocitySkinnedShader;
}

} // namespace fbzz::renderer
