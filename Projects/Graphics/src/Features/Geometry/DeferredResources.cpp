/// @file    DeferredResources.cpp
/// @brief   DeferredResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/DeferredResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Math/Scalar/MathUtils.hpp>
#include <Math/LinearAlgebra/Vector4.hpp>
#include <Graphics/RHI/State/RenderState.hpp>

namespace fbzz::renderer {
void DeferredResources::CreateResources(ResourceManager& resources)
{
    // Deferred 描画に使うシェーダーと、直接ライトマップ用の資源を作る。描画システムの初期化時に 1 回呼ばれる。
    gbufferShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBuffer.hlsl");
    // 束ねた不透明メッシュ用の変種。@see Docs/design/gpu-instancing.md
    gbufferInstancedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBufferInstanced.hlsl");
    // スキンドを GBuffer へ入れる経路のフォールバック。@see Docs/design/pipeline-boundary.md
    gbufferSkinnedShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/GBufferSkinned.hlsl");
    deferredLightingShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DeferredLighting.hlsl");
    directLightmapShader = resources.Shaders().Load("Assets/Shaders/Pipeline/Deferred/DirectLightmap.hlsl");
    // 直接ライトマップのタイル情報を渡す定数バッファと、両面描画用の PSO を作る。PSO は加算ブレンド (HDR へ明るさを足す)・深度テスト無し・両面描画で、受光メッシュの明るさだけを足し込むために使う。
    directLightmapTileConstants.Reset(resources.Buffers().CreateConstant(DIRECT_LIGHTMAP_MAX_TILES * sizeof(math::Vector4)));
    directLightmapTwoSided.Reset(resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::ADDITIVE, renderer::DepthMode::DEPTH_OFF}));
}

void DeferredResources::ReleaseResources(ResourceManager& /*resources*/)
{
    // 作った資源を手放す。描画システムの終了時やデバイス再作成の前に呼ばれる。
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
    // 描画パスが使う共有のハンドル表へ、Deferred 用のシェーダーを渡す。
    handles.gbufferShader = gbufferShader;
    handles.gbufferInstancedShader = gbufferInstancedShader;
    handles.gbufferSkinnedShader = gbufferSkinnedShader;
    handles.deferredLightingShader = deferredLightingShader;
}

} // namespace fbzz::renderer
