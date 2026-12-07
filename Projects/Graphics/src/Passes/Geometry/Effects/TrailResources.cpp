/// @file    TrailResources.cpp
/// @brief   TrailResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {
void TrailResources::CreateResources(ResourceManager& resources)
{
    trailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/Trail.hlsl");
    meshTrailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/MeshTrail.hlsl");
    skinnedMeshTrailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/SkinnedMeshTrail.hlsl");
    trailPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_READ
    });
    meshTrailPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_READ
    });
    meshTrailDoubleSidedPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_READ
    });
}

void TrailResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    trailShader = {};
    meshTrailShader = {};
    skinnedMeshTrailShader = {};
    ReleaseHandle(resources, trailPSO);
    ReleaseHandle(resources, meshTrailPSO);
    ReleaseHandle(resources, meshTrailDoubleSidedPSO);
}

void TrailResources::Bind(RenderPassHandles& handles) const
{
    handles.trailShader = trailShader;
    handles.meshTrailShader = meshTrailShader;
    handles.skinnedMeshTrailShader = skinnedMeshTrailShader;
    handles.trailPSO = trailPSO;
    handles.meshTrailPSO = meshTrailPSO;
    handles.meshTrailDoubleSidedPSO = meshTrailDoubleSidedPSO;
}

} // namespace fbzz::renderer
