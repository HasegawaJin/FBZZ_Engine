/// @file    TrailResources.cpp
/// @brief   TrailResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Effects/TrailResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {
void TrailResources::CreateResources(ResourceManager& resources)
{
    // 軌跡 (トレイル) とメッシュ残像に使うシェーダーと PSO を作る。初期化時に呼ばれる。
    trailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/Trail.hlsl");
    meshTrailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/MeshTrail.hlsl");
    skinnedMeshTrailShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/SkinnedMeshTrail.hlsl");
    // 軌跡は、カリングなしで両面を描く。メッシュ残像は片面 (meshTrailPSO) と両面 (meshTrailDoubleSidedPSO) を用意する。
    // いずれもアルファブレンドで、深度は読むだけ (手前の物体には隠れるが、深度は書かない)。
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
    // 描画パスが使うハンドルの置き場へ、ここで持っているシェーダーと PSO を渡す。
    handles.trailShader = trailShader;
    handles.meshTrailShader = meshTrailShader;
    handles.skinnedMeshTrailShader = skinnedMeshTrailShader;
    handles.trailPSO = trailPSO;
    handles.meshTrailPSO = meshTrailPSO;
    handles.meshTrailDoubleSidedPSO = meshTrailDoubleSidedPSO;
}

} // namespace fbzz::renderer
