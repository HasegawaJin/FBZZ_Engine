/// @file    ParticleResources.cpp
/// @brief   ParticleResources の作成・解放と、描画パスへのハンドルの受け渡し。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Passes/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Pipeline/Resources/OwnerHandles.hpp>
#include <Graphics/Renderer/Resources/ResourceManager.hpp>
#include <Graphics/Pipeline/Resources/RenderPassHandles.hpp>
#include <Graphics/Pipeline/Resources/Constants/CameraConstantsCB.hpp>
#include <Graphics/Passes/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Renderer/Materials/Material.hpp>
#include <Graphics/Renderer/State/RenderState.hpp>
#include <vector>

namespace fbzz::renderer {
void ParticleResources::CreateResources(ResourceManager& resources)
{
    particleShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/Particle.hlsl");
    particleCpuInstanceShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleCpuInstances.hlsl");
    particleCpuInstanceReactiveShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactiveCpuInstances.hlsl");
    particleCpuInstanceOverdrawShader = resources.Shaders().Load("Assets/Shaders/Debug/ParticleOverdrawCpuInstances.hlsl");
    particleGpuSimCS = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGpuSim.cs.hlsl");
    particleGpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGPU.hlsl");
    // GPU ソート 3 段 (キー生成 / グローバル段 / LDS 段)。sortMode != None のときだけ走る。
    particleGpuSortKeysCS = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGpuSortKeys.cs.hlsl");
    particleGpuSortStepCS = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGpuSortStep.cs.hlsl");
    particleGpuSortLocalCS = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGpuSortLocal.cs.hlsl");
    particleGpuMeshShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleGpuMesh.hlsl");
    // 自己影: 光源から見た密度を積む。selfShadowStrength > 0 のエミッターがあるときだけ走る。
    particleSelfShadowShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleSelfShadowDensity.hlsl");
    // パーティクル自己影: 光源側の密度 RT と、光源行列を入れる専用 frame CB。
    // RenderPassHandles は毎フレーム作り直される値型なので、パス側で遅延生成すると RT を漏らす。
    // 解像度が固定なのは、拾うのが「煙の内部で光がどれだけ減るか」という低周波の情報だから。
    particleSelfShadowFrameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    particlePSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_READ
    });
    particleAlphaPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_READ
    });
    particlePremultipliedPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::PREMULTIPLIED,
        renderer::DepthMode::DEPTH_READ
    });
    particleGpuPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ADDITIVE,
        renderer::DepthMode::DEPTH_READ
    });
    particleGpuAlphaPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::ALPHA_BLEND,
        renderer::DepthMode::DEPTH_READ
    });
    particleGpuPremultipliedPSO = resources.Pipelines().Create({
        renderer::RasterizerMode::SOLID_NOCULL,
        renderer::BlendMode::PREMULTIPLIED,
        renderer::DepthMode::DEPTH_READ
    });

    // パーティクルのクワッド用インデックスバッファ (最大描画数分を事前確保)。
    // 頂点側は共有せず、描画時に DynamicVertexBufferPool から 1 エミッターぶんずつ借りる。
    std::vector<uint32_t> indices;
    indices.reserve(kMaxParticleDraw * 6);
    for (int i = 0; i < kMaxParticleDraw; ++i) {
        const uint32_t base = static_cast<uint32_t>(i * 4);
        indices.insert(indices.end(), { base, base + 1, base + 2, base + 1, base + 3, base + 2 });
    }
    particleIB = resources.Buffers().CreateIndex(indices.data(), static_cast<uint32_t>(indices.size()));
}

void ParticleResources::ReleaseResources(ResourceManager& resources)
{
    // シェーダーは Shaders().Load の共有キャッシュが持つので、ここではハンドルを捨てるだけにする。
    particleShader = {};
    particleGpuSimCS = {};
    particleGpuShader = {};
    particleGpuSortKeysCS = {};
    particleGpuSortStepCS = {};
    particleGpuSortLocalCS = {};
    particleGpuMeshShader = {};
    particleSelfShadowShader = {};
    particleSelfShadowRT.Release(resources);
    ReleaseHandle(resources, particleSelfShadowFrameCB);
    ReleaseHandle(resources, particlePSO);
    ReleaseHandle(resources, particleAlphaPSO);
    ReleaseHandle(resources, particlePremultipliedPSO);
    ReleaseHandle(resources, particleGpuPSO);
    ReleaseHandle(resources, particleGpuAlphaPSO);
    ReleaseHandle(resources, particleGpuPremultipliedPSO);
    ReleaseHandle(resources, particleIB);
    particleReactiveShader = {};
    particleReactiveGpuShader = {};
    particleOverdrawShader = {};
    particleHeatmapShader = {};
    particleCpuInstanceShader = {};
    particleCpuInstanceReactiveShader = {};
    particleCpuInstanceOverdrawShader = {};
    particleVertexPool.ReleaseAll(resources);
    particleTrailVertexPool.ReleaseAll(resources);
    particleCpuInstancePool.ReleaseAll(resources);
}

void ParticleResources::Prepare(ResourceManager& resources)
{
    (void)particleSelfShadowRT.Ensure(resources, RenderPassHandles::kSelfShadowResolution,
                                      RenderPassHandles::kSelfShadowResolution, 1);
}

void ParticleResources::Bind(RenderPassHandles& handles) const
{
    handles.particleShader = particleShader;
    handles.particleGpuSimCS = particleGpuSimCS;
    handles.particleGpuShader = particleGpuShader;
    handles.particleGpuSortKeysCS = particleGpuSortKeysCS;
    handles.particleGpuSortStepCS = particleGpuSortStepCS;
    handles.particleGpuSortLocalCS = particleGpuSortLocalCS;
    handles.particleGpuMeshShader = particleGpuMeshShader;
    handles.particleSelfShadowShader = particleSelfShadowShader;
    handles.particleSelfShadowRT = particleSelfShadowRT;
    handles.particleSelfShadowFrameCB = particleSelfShadowFrameCB;
    handles.particlePSO = particlePSO;
    handles.particleAlphaPSO = particleAlphaPSO;
    handles.particlePremultipliedPSO = particlePremultipliedPSO;
    handles.particleGpuPSO = particleGpuPSO;
    handles.particleGpuAlphaPSO = particleGpuAlphaPSO;
    handles.particleGpuPremultipliedPSO = particleGpuPremultipliedPSO;
    handles.particleIB = particleIB;
}

} // namespace fbzz::renderer
