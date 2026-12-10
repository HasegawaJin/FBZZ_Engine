/// @file    ParticleResources.cpp
/// @brief   ParticleResources の作成・解放。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Frame/Resources/OwnerHandles.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/RHI/State/RenderState.hpp>
#include <vector>

namespace fbzz::renderer {
void ParticleResources::CreateResources(ResourceManager& resources)
{
    // パーティクルに使うシェーダー・PSO・定数バッファー・インデックスバッファーを作る。初期化時に呼ばれる。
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
    // パス側で遅延生成するとビューごとに RT が作られて漏れるので、持ち主が 1 つだけ持つ。
    // 解像度が固定なのは、拾うのが「煙の内部で光がどれだけ減るか」という低周波の情報だから。
    particleSelfShadowFrameCB = resources.Buffers().CreateConstant(sizeof(PerFrameCB));
    // パーティクル用の PSO は、ブレンド方式 (加算・アルファ・乗算済みアルファ) ごとに、CPU 粒子用と GPU 粒子用を作る。
    // どれも、カリングなし (板は両面見える)、深度は読むだけ (物体の裏に隠れるが、粒子同士は深度を書かず重ねる)。
    particlePSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::ADDITIVE, renderer::DepthMode::DEPTH_READ});
    particleAlphaPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::ALPHA_BLEND, renderer::DepthMode::DEPTH_READ});
    particlePremultipliedPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::PREMULTIPLIED, renderer::DepthMode::DEPTH_READ});
    particleGpuPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::ADDITIVE, renderer::DepthMode::DEPTH_READ});
    particleGpuAlphaPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::ALPHA_BLEND, renderer::DepthMode::DEPTH_READ});
    particleGpuPremultipliedPSO = resources.Pipelines().Create({renderer::RasterizerMode::SOLID_NOCULL, renderer::BlendMode::PREMULTIPLIED, renderer::DepthMode::DEPTH_READ});

    // パーティクルのクワッド用インデックスバッファ (最大描画数分を事前確保)。
    // 頂点側は共有せず、描画時に DynamicVertexBufferPool から 1 エミッターぶんずつ借りる。
    // 板 (四角形) 1 枚は頂点 4 つ。三角形 2 つで描くので、インデックスは 6 個 (0,1,2 と 1,3,2)。
    // 全粒子で共通に使えるよう、最大描画数ぶんを最初に作っておく。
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
    ReleaseHandle(resources, particleSelfShadowFrameCB, particlePSO, particleAlphaPSO, particlePremultipliedPSO);
    ReleaseHandle(resources, particleGpuPSO, particleGpuAlphaPSO, particleGpuPremultipliedPSO, particleIB);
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
    // 自己影の密度を積むテクスチャを、決まった大きさで用意する。毎フレーム呼ばれる。
    (void)particleSelfShadowRT.Ensure(resources, kSelfShadowResolution, kSelfShadowResolution, 1);
}

} // namespace fbzz::renderer
