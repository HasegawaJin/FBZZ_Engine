/// @file    ParticleReactivePass.cpp
/// @brief   パーティクルが TAA へ与える影響のマスクを、色パスの描画記録から描き直す。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleReactivePass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {
namespace {

/// @brief 反応マスクの描画先。使うのは赤の 1 つだけで、隠れた画素はシェーダーが捨てる。
/// @note 既定の形 (4 色と深度) だと、煙が画面いっぱいに重なったときに、使わない色と深度まで毎回書くことになる。
constexpr RenderTargetDesc REACTIVE_MASK_DESC{ 1u, Format::R16F, /*withDepth=*/false };

void ReplayParticleReactiveDraws(const ViewCore& core,
    ResourceHandle<ShaderTag> cpuShader, ResourceHandle<ShaderTag> gpuShader)
{
    // 粒子の描画記録 (ブラックボード) をもとに、反応マスクを描き直す関数。マスクは、粒子がある画素で TAA (過去の絵との混ぜ合わせ) の影響を弱めるのに使う。
    // 本番描画と同じ板・同じ形を、マスク用のシェーダーへ差し替えて描く。
    // 記録が今のシーン・フレームのものでなければ、描き直さない。
    if (!particle_draw::HasCurrentParticleDraws(core)) {
        return;
    }
    const auto& particles = core.Owner<ParticleResources>();
    const auto instanceShader = particles.particleCpuInstanceReactiveShader;
    const auto sceneDepth = core.Resources().RenderTargets().GetDepthTexture(core.Res().Target(resname::DECAL_DEPTH));
    // マスクの描画命令に、速度のテクスチャと深度を足して提出する小さな関数 (ラムダ)。
    const auto submitMask = [&](DrawCall draw, const ParticleViewDraws::Bindings& bindings) {
        draw.textures[srv::PARTICLE_MOTION] = bindings.motionVectorTexture;
        draw.textures[srv::DEPTH] = sceneDepth;
        core.Commands().Submit(draw, core.Resources());
    };

    // 本番描画と同じ形を加算し、重なった粒子ほどマスクを濃くする。
    const auto& draws = core.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    for (const auto& record : draws.billboards) {
        const auto shader = record.instances.IsValid() ? instanceShader : cpuShader;
        if (!shader.IsValid()) {
            continue;
        }
        submitMask(particle_draw::MakeParticleBillboardDraw(record, core, shader, particles.particleReactivePSO), record.bindings);
    }
    if (!gpuShader.IsValid()) {
        return;
    }
    for (const auto& record : draws.gpu) {
        if (!record.particleBuffer.IsValid() || record.drawCount <= 0) {
            continue;
        }
        submitMask(particle_draw::MakeGpuParticleBillboardDraw(record, core, gpuShader, particles.particleReactivePSO), record.bindings);
    }
}

} // namespace

void ExecuteParticleReactivePass(const ViewCore& core, renderer::SizedRenderTarget& reactiveRT)
{
    // 粒子の反応マスク (TAA のための補助画像) を作るパス。TAA が有効なときだけ動く。
    // マスク用のレンダーターゲットを用意し、クリアしてから、描画記録を描き直す。作れたらブラックボードの PARTICLE_REACTIVE_VALID を true にして、TAA に使ってよいと知らせる。
    auto& renderer = core.Commands();
    auto& resources = core.Resources();
    bool& reactiveValid = core.Res().Blackboard(bbkey::PARTICLE_REACTIVE_VALID);
    reactiveValid = false;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    if (!particles.particleIB.IsValid() || !particles.particleReactivePSO.IsValid()) {
        return;
    }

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
    (void)reactiveRT.Ensure(resources, core.Layout().width, core.Layout().height, REACTIVE_MASK_DESC);
    if (!reactiveRT.IsValid()) {
        return;
    }

    renderer.SetRenderTarget(reactiveRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 0.0f });
    ReplayParticleReactiveDraws(core, cpuShader, gpuShader);
    // DX12 は別の RT へ切り替えたときに初めて、この RT を読み取り状態へ戻す。TAA はその状態を前提に読む。
    renderer.SetRenderTarget(core.Res().Target(resname::HDR), resources);
    reactiveValid = true;
}

void ParticleReactivePass::Setup(PassBuilder& builder, const Plan&) const
{
    // 反応マスクのパスは、デカール用の深度を読み、HDR バッファーを読み書きし、粒子の描画記録 (あれば) を読むことを宣言する。
    builder.Read(resname::DECAL_DEPTH).ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::PARTICLE_VIEW_DRAWS)
           .WriteBlackboard(bbkey::PARTICLE_REACTIVE_VALID);
}

bool ParticleReactivePass::IsEnabled(const Plan& plan) const
{
    // TAA が有効なときだけ、このパスを動かす。判定はビューを組む側が taaActive へ載せている (RenderSettings::IsTaaActive)。
    return plan.screenSpace.taaActive;
}

void ParticleReactivePass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // 反応マスクを描く。マスクの描画先は、このビューの書き込める資源 (particleReactiveRT) を使う。
    ExecuteParticleReactivePass(in.core, in.view.particleReactiveRT);
}

FBZZ_DEFINE_PASS_WITH(ParticleReactivePass, FBZZ_GRAPHICS_API);
}
