/// @file    ParticleOverdrawPass.cpp
/// @brief   パーティクルの重なり枚数を計数し、ヒートマップとして HDR へ重ねる。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawPass.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleOverdrawStats.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <span>
#include <vector>

namespace fbzz::renderer {
namespace {

ParticleOverdrawStats ReadParticleOverdrawStats(const RenderViewInputs& context, ResourceHandle<RenderTargetTag> target)
{
    // 重なり枚数を数えたレンダーターゲットを CPU へ読み戻し、統計 (被覆率・平均枚数など) を計算する関数。読み戻しを伴うので、診断のときだけ使う。
    std::vector<float> counts;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (!context.resourceOps.CaptureRenderTargetToLinearRGBA(target, context.resources, counts, width, height)) {
        return {};
    }
    return ComputeParticleOverdrawStats(counts, width, height, context.frameStamp);
}

} // namespace

void ExecuteParticleOverdrawPass(const RenderViewInputs& ctx)
{
    // パーティクルのオーバードロー (同じ画素に何枚の粒子が重なっているか) を可視化するパス。診断のための機能で、設定で有効にしたときだけ動く。
    // 粒子を数える専用のシェーダーで 1 枚ずつ加算して枚数を数え、結果を色 (ヒートマップ) にして HDR バッファーへ出す。
    if (!ctx.settings.particleOverdrawView) {
        return;
    }

    auto& renderer = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    if (!h.particleIB.IsValid()) {
        return;
    }

    // 計数 RT とシェーダーは診断を有効にしたときだけ作る。
    // デバイスロストや再初期化のあとの作り直しは SizedRenderTarget が世代の印で判断する。
    // 計数先はビューが持つ (理由は `VfxPassHandles::particleOverdrawRT` のコメント参照)。
    if (!h.particleOverdrawRT) {
        return;
    }
    renderer::SizedRenderTarget& overdrawRT = *h.particleOverdrawRT;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    auto& countShader = particles.particleOverdrawShader;
    auto& heatmapShader = particles.particleHeatmapShader;
    // 計数用とヒートマップ用のシェーダーを、無ければ読み込む。
    if (!resources.Get(countShader)) {
        countShader = resources.Shaders().Load("Assets/Shaders/Debug/ParticleOverdraw.hlsl");
    }
    if (!resources.Get(heatmapShader)) {
        heatmapShader = resources.Shaders().Load("Assets/Shaders/Debug/OverdrawHeatmap.hlsl");
    }
    if (!countShader.IsValid() || !heatmapShader.IsValid()) {
        return;
    }
    // 計数先を画面と同じ大きさで用意する。
    (void)overdrawRT.Ensure(resources, ctx.width, ctx.height, 1);
    if (!overdrawRT.IsValid()) {
        return;
    }

    // 計数: 黒でクリアし、パーティクルを 1 枚あたり R+1 で積む。
    renderer.SetRenderTarget(overdrawRT, resources);
    renderer.Clear({ 0.0f, 0.0f, 0.0f, 1.0f });

    // Particle パスが本番描画に使ったバッファとクワッド数をそのまま数え直す
    // (作り直すと「実際に描いた形」とずれて測る意味がなくなる)。
    // GPU シミュレーションとメッシュパーティクルは対象外。
    // 本番の粒子描画で記録した内容 (ブラックボード) が今のものであれば、それを取り出す。古ければ空にして何も数えない。
    const auto billboardDraws = particle_draw::HasCurrentParticleDraws(ctx)
        ? std::span<const ParticleViewDraws::Billboard>{ctx.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).billboards}
        : std::span<const ParticleViewDraws::Billboard>{};
    // 記録した板の描画を、計数用のシェーダーに差し替えて、同じ形で描き直す。
    for (const auto& record : billboardDraws) {
        const auto shader = record.instances.IsValid() ? particles.particleCpuInstanceOverdrawShader : countShader;
        if (!shader.IsValid()) {
            continue;
        }

        const auto draw = particle_draw::MakeParticleBillboardDraw(record, h, shader, h.particlePSO);
        renderer.Submit(draw, resources);
    }

    // ヒートマップ化して HDR へ上書きする。
    renderer.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

    // 要求があったフレームだけ、計数先を描画ターゲットから外して GPU から読み戻す。
    if (ctx.settings.particleOverdrawReadback) {
        SetLastParticleOverdrawStats(ReadParticleOverdrawStats(ctx, overdrawRT));
    }

    // 計数の結果を、全画面三角形で色分けして HDR バッファーへ描く。
    renderer::DrawCall heatmap;
    heatmap.shader = heatmapShader;
    // Alpha Blendではlayers=0の透明ピクセルに元のモデル描画を残せる。
    // 計数対象はParticleのままなので、モデル自身をOverdraw枚数へ加算はしない。
    // モデルも重ねて見せる設定のときは、アルファブレンドの PSO で、枚数が 0 の画素は元の画を残す。そうでなければ上書きする PSO を使う。
    heatmap.pipelineState = ctx.settings.particleOverdrawIncludeModels
        ? h.volumetricCloudPSO : h.postprocPSO;
    heatmap.vertexCount = 3;
    heatmap.textures[srv::OVERDRAW] = resources.RenderTargets().GetColorTexture(overdrawRT, 0);
    renderer.Submit(heatmap, resources);
}

void ParticleOverdrawPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // 重なり表示のパスは、HDR バッファーを読み書きし、粒子の描画記録 (あれば) を読むことを宣言する。
    builder.ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticleOverdrawPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 重なり表示のパスで使う PSO を、描画前に作らせる。シェーダーが未読み込みなら読み込む。
    const auto& h = ctx.handles;
    auto& resources = ctx.resources;
    auto& particles = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    if (!resources.Get(particles.particleOverdrawShader)) {
        particles.particleOverdrawShader = resources.Shaders().Load("Assets/Shaders/Debug/ParticleOverdraw.hlsl");
    }
    if (!resources.Get(particles.particleHeatmapShader)) {
        particles.particleHeatmapShader = resources.Shaders().Load("Assets/Shaders/Debug/OverdrawHeatmap.hlsl");
    }
    // 計数先は Execute の中で初めて作られるので、構成を値で渡す。
    const auto layout = particle_draw::DefaultColorTargetLayout();
    RequestDrawPipelineWithLayout(sink, particles.particleOverdrawShader, h.particlePSO, layout);
    RequestDrawPipelineWithLayout(sink, particles.particleCpuInstanceOverdrawShader, h.particlePSO, layout);
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    if (hdr.IsValid()) {
        RequestDrawPipeline(sink, particles.particleHeatmapShader,
            ctx.settings.particleOverdrawIncludeModels ? h.volumetricCloudPSO : h.postprocPSO, hdr);
    }
}

bool ParticleOverdrawPass::IsEnabled(const RenderViewInputs& ctx) const
{
    // 重なり表示の設定が有効なときだけ、このパスを動かす。
    return ctx.settings.particleOverdrawView;
}

void ParticleOverdrawPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // パス実行の入口。実処理は ExecuteParticleOverdrawPass に任せる。
    ExecuteParticleOverdrawPass(ctx);
}
}
