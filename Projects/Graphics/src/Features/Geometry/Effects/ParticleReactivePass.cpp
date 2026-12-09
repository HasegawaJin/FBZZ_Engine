/// @file    ParticleReactivePass.cpp
/// @brief   パーティクルが TAA へ与える影響のマスクを、色パスの描画記録から描き直す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {
namespace {

void ReplayParticleReactiveDraws(const RenderViewInputs& context,
    ResourceHandle<ShaderTag> cpuShader, ResourceHandle<ShaderTag> gpuShader)
{
    // 粒子の描画記録 (ブラックボード) をもとに、反応マスクを描き直す関数。マスクは、粒子がある画素で TAA (過去の絵との混ぜ合わせ) の影響を弱めるのに使う。
    // 本番描画と同じ板・同じ形を、マスク用のシェーダーへ差し替えて描く。
    // 記録が今のシーン・フレームのものでなければ、描き直さない。
    if (!particle_draw::HasCurrentParticleDraws(context)) {
        return;
    }
    const auto& handles = context.handles;
    const auto instanceShader = context.resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleCpuInstanceReactiveShader;
    const auto sceneDepth = context.resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::DECAL_DEPTH));
    // マスクの描画命令に、速度のテクスチャと深度を足して提出する小さな関数 (ラムダ)。
    const auto submitMask = [&](DrawCall draw, const ParticleViewDraws::Bindings& bindings) {
        draw.textures[srv::PARTICLE_MOTION] = bindings.motionVectorTexture;
        draw.textures[srv::DEPTH] = sceneDepth;
        context.commands.Submit(draw, context.resources);
    };

    // 本番描画と同じ形を加算し、重なった粒子ほどマスクを濃くする。
    const auto& draws = context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    for (const auto& record : draws.billboards) {
        const auto shader = record.instances.IsValid() ? instanceShader : cpuShader;
        if (!shader.IsValid()) {
            continue;
        }
        submitMask(particle_draw::MakeParticleBillboardDraw(record, handles, shader, handles.particlePSO), record.bindings);
    }
    if (!gpuShader.IsValid() || !handles.particleGpuPSO.IsValid()) {
        return;
    }
    for (const auto& record : draws.gpu) {
        if (!record.particleBuffer.IsValid() || record.drawCount <= 0) {
            continue;
        }
        submitMask(particle_draw::MakeGpuParticleBillboardDraw(record, handles, gpuShader, handles.particleGpuPSO), record.bindings);
    }
}

} // namespace

void ExecuteParticleReactivePass(const RenderViewInputs& ctx)
{
    // 粒子の反応マスク (TAA のための補助画像) を作るパス。TAA が有効なときだけ動く。
    // マスク用のレンダーターゲットを用意し、クリアしてから、描画記録を描き直す。作れたらブラックボードの PARTICLE_REACTIVE_VALID を true にして、TAA に使ってよいと知らせる。
    auto& renderer = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    bool& reactiveValid = ctx.Res().Blackboard(bbkey::PARTICLE_REACTIVE_VALID);
    reactiveValid = false;
    if (h.particleReactiveRT == nullptr || !h.particleIB.IsValid()) {
        return;
    }

    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    auto& cpuShader = particles.particleReactiveShader;
    auto& gpuShader = particles.particleReactiveGpuShader;
    // CPU 粒子用と GPU 粒子用のマスクシェーダーを、無ければ読み込む。
    if (!resources.Get(cpuShader)) {
        cpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactive.hlsl");
    }
    if (!resources.Get(gpuShader)) {
        gpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactiveGPU.hlsl");
    }
    if (!cpuShader.IsValid()) {
        return;
    }
    renderer::SizedRenderTarget& reactiveRT = *h.particleReactiveRT;
    (void)reactiveRT.Ensure(resources, ctx.width, ctx.height, 1);
    if (!reactiveRT.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(reactiveRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    ReplayParticleReactiveDraws(ctx, cpuShader, gpuShader);
    // DX12 は別の RT へ切り替えたときに初めて、この RT を読み取り状態へ戻す。TAA はその状態を前提に読む。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);
    reactiveValid = true;
}

void ParticleReactivePass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // 反応マスクのパスは、デカール用の深度を読み、HDR バッファーを読み書きし、粒子の描画記録 (あれば) を読むことを宣言する。
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::PARTICLE_VIEW_DRAWS)
           .WriteBlackboard(bbkey::PARTICLE_REACTIVE_VALID);
}

void ParticleReactivePass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 反応マスクのパスで使う PSO を、描画前に作らせる。粒子が無ければ何もしない。
    if (!ctx.renderInputs || ctx.renderInputs->View().particles.empty()) {
        return;
    }
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    if (!resources.Get(particles.particleReactiveShader)) {
        particles.particleReactiveShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactive.hlsl");
    }
    if (!resources.Get(particles.particleReactiveGpuShader)) {
        particles.particleReactiveGpuShader = resources.Shaders().Load("Assets/Shaders/Material/Effects/ParticleReactiveGPU.hlsl");
    }
    // 反応マスクは本番描画と同じ形を数え直す。描画先は Execute の中で初めて作られるので、構成を値で渡す。
    const auto layout = particle_draw::DefaultColorTargetLayout();
    RequestDrawPipelineWithLayout(sink, particles.particleReactiveShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleCpuInstanceReactiveShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleReactiveGpuShader, h.particleGpuPSO, layout);
}

bool ParticleReactivePass::IsEnabled(const RenderViewInputs& ctx) const
{
    // TAA が有効なときだけ、このパスを動かす。
    return ctx.settings.IsTaaActive();
}

void ParticleReactivePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // パス実行の入口。実処理は ExecuteParticleReactivePass に任せる。
    ExecuteParticleReactivePass(ctx);
}
}
