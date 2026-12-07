/// @file    DeferredResources.cpp
/// @brief   DeferredResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/DeferredResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>

namespace fbzz::renderer {
void DeferredResources::CreateResources(ResourceManager& resources)
{
    gbufferShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    // 束ねた不透明メッシュ用の変種。@see Docs/design/gpu-instancing.md
    gbufferInstancedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBufferInstanced.hlsl");
    // スキンドを GBuffer へ入れる経路のフォールバック。@see Docs/design/pipeline-boundary.md
    gbufferSkinnedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBufferSkinned.hlsl");
    deferredLightingShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DeferredLighting.hlsl");
    directLightmapShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DirectLightmap.hlsl");
    directLightmapTileConstants.Reset(resources.Buffers().CreateConstant(DIRECT_LIGHTMAP_MAX_TILES * sizeof(math::Vector4)));
    directLightmapTwoSided.Reset(resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_OFF
    }));
}

void DeferredResources::ReleaseResources(ResourceManager& /*resources*/)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    gbufferShader = {};
    gbufferInstancedShader = {};
    gbufferSkinnedShader = {};
    deferredLightingShader = {};
    directLightmapShader = {};
    directLightmapTileConstants.Reset();
    directLightmapTwoSided.Reset();
}

void DeferredResources::Bind(RenderPassHandles& handles) const
{
    handles.gbufferShader = gbufferShader;
    handles.gbufferInstancedShader = gbufferInstancedShader;
    handles.gbufferSkinnedShader = gbufferSkinnedShader;
    handles.deferredLightingShader = deferredLightingShader;
}

} // namespace fbzz::renderer
