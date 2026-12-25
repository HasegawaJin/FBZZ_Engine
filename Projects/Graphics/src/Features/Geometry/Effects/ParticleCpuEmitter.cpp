/// @file    ParticleCpuEmitter.cpp
/// @brief   CPU シミュレーション粒子の板の転送と、エミッター 1 つ分の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Frame/RenderData/Effects/ParticleColorSpace.hpp>
#include <Graphics/RHI/Resources/Buffers/DynamicBufferPool.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::renderer::particle_draw {
namespace {

/// @brief 描画順の板のデータを、色と後続パスが参照するバッファへ 1 回だけ転送する。
/// @return 資源の確保に失敗した場合は空の描画記録。
ParticleViewDraws::Billboard UploadCpuParticleBillboards(const GeometryDrawParts& parts,
    const RenderParticleInput& emitter, ParticleDrawRange particles, const math::Vector4& trailTint,
    ParticlePassScratch& scratch)
{
    // CPU で動かした粒子の板のデータを、描画に使う GPU のバッファーへ転送する関数。
    // 可能ならインスタンス (板 1 枚を 1 レコード) で、そうでなければ頂点 (板 1 枚を 4 頂点) で転送する。転送できない場合は空の記録を返す。
    auto& resources = parts.visibility.core.Resources();
    auto& particleOwner = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    const auto& trail = emitter.settings.trail;
    ParticleViewDraws::Billboard record{.bindings = ReadParticleBindings(emitter)};
    // インスタンス描画が使えるか。カスタムシェーダーを使わず、自己影が無く、インスタンス用のシェーダー (通常・反応マスク・重なり表示用) がそろっているときだけ true。
    const bool canDrawInstances = !emitter.runtime.customShader.IsValid()
        && emitter.runtime.material.selfShadowStrength <= 0.0f
        && particleOwner.particleCpuInstanceShader.IsValid() && particleOwner.particleCpuInstanceReactiveShader.IsValid()
        && (!scratch.settings.overdrawView || particleOwner.particleCpuInstanceOverdrawShader.IsValid());
    // インスタンスのレコードを作って、プールから借りたバッファーへ書き込む。借りられなければ頂点の方式へ進む。
    if (canDrawInstances) {
        auto& instances = scratch.instances;
        record.quadCount = BuildParticleBillboardInstances(particles, trail, trailTint, instances);
        constexpr auto STRIDE = static_cast<uint32_t>(sizeof(ParticleBillboardInstance));
        record.instances = particleOwner.particleCpuInstancePool.Acquire(resources, instances.size(), STRIDE);
        if (record.instances.IsValid()) {
            resources.Update(record.instances, instances.data(), static_cast<uint32_t>(instances.size() * STRIDE));
            return record;
        }
    }

    // 頂点方式。板の頂点を作り、プールから借りた頂点バッファーへ書き込む。借りられなければ空の記録を返す。
    // カスタム頂点や光源視点の密度描画は既存レイアウトを使う。レコード用の資源を借りられない場合もここへ戻る。
    auto& vertices = scratch.vertices;
    record.quadCount = BuildParticleBillboards(particles, trail, trailTint, vertices);
    constexpr auto STRIDE = static_cast<uint32_t>(sizeof(ParticleVertex));
    record.vertexBuffer = particleOwner.particleVertexPool.Acquire(resources, vertices.size(), STRIDE);
    if (!record.vertexBuffer.IsValid()) {
        return {};
    }
    resources.Update(record.vertexBuffer, vertices.data(), static_cast<uint32_t>(vertices.size() * STRIDE));
    return record;
}

} // namespace

void DrawCpuParticleEmitter(const RenderParticleInput& emitter, const GeometryDrawParts& parts, RenderPassOutputs& out, ParticlePassScratch& scratch)
{
    // CPU シミュレーションの粒子エミッター 1 つを描く関数。描画順の決定 → 板のデータ転送 → (必要なら) 自己影の密度の描画 → 色の描画 → (必要なら) トレイルのリボンの描画の順で行う。
    // カメラの位置とソート方法に従って、描画順に並べた粒子を求める。粒子が 0 個なら何もしない。
    const ParticleDrawRange drawRange = OrderParticlesForDraw(emitter.runtime.particles,
        static_cast<std::size_t>(emitter.drawCount), emitter.settings.sortMode, parts.visibility.core.GetCamera().m_position, scratch.ordering);
    if (drawRange.Size() == 0) {
        return;
    }

    const auto& particles = parts.visibility.core.Owner<ParticleResources>();
    // ブレンド方式から PSO を選ぶ。PSO かテクスチャが無ければ描けない。
    const auto pipelineState = SelectParticlePSO(
        emitter, particles.particlePSO, particles.particleAlphaPSO, particles.particlePremultipliedPSO);
    if (!pipelineState.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }

    const auto& trail = emitter.settings.trail;
    // トレイルをリボン (連続した帯) で描く設定か。リボンでない板のトレイルの色味は、sRGB から線形へ変換して使う。
    const bool ribbonTrail = trail.trailEnabled && trail.trailRibbon;
    const auto trailTint = trail.trailEnabled && !ribbonTrail
        ? ParticleSrgbToLinear(trail.trailColorTint) : trail.trailColorTint;
    const auto record = UploadCpuParticleBillboards(parts, emitter, drawRange, trailTint, scratch);
    if (record.quadCount == 0) {
        return;
    }

    // 自己影には、色パスへ渡すのと同じ頂点を光源から描き直して使う。
    // 屈折する材質なら、描画の前に画面の HDR の色を取り直す。
    RecaptureDistortionSource(emitter, parts, scratch);
    // 自己影 (粒子が自分の影を落とす効果) を使う場合は、光源側から見た粒子の密度を描いておく。
    const bool selfShadowReady = emitter.runtime.material.selfShadowStrength > 0.0f
        && PrepareParticleSelfShadowTarget(parts, scratch.selfShadowCleared);
    if (selfShadowReady) {
        AccumulateParticleSelfShadowDensity(emitter, record.quadCount, record.vertexBuffer, parts);
    }

    // 使うシェーダーを選ぶ。カスタムが無ければ標準の粒子シェーダー、インスタンス方式なら、使う機能に合うインスタンス用のシェーダー。
    auto shader = emitter.runtime.customShader.IsValid() ? emitter.runtime.customShader : particles.particleShader;
    if (record.instances.IsValid()) {
        shader = SelectParticleInstanceShader(particles, emitter.constants.effectsFlags,
            parts.visibility.core.PassInputs().Lighting().clusterLightMode);
    }
    // 描画命令を組み立て、材質・影・屈折元などの束縛を足して提出する。自己影が使えるなら、その密度テクスチャも渡す。
    auto draw = MakeParticleBillboardDraw(record, parts.visibility.core, shader, pipelineState);
    BindParticleColorInputs(draw, emitter, scratch.sceneColor, parts);
    if (selfShadowReady) {
        draw.textures[srv::PARTICLE_DENSITY] = parts.visibility.core.Resources().RenderTargets().GetColorTexture(particles.particleSelfShadowRT, 0);
    }
    SubmitCounted(parts.visibility.core, out, draw);
    // 描いた内容を、ブラックボード (パス間で共有する記録置き場) へ残す。後続のパス (反応マスクや重なり表示) が同じ内容を描き直せる。
    parts.visibility.core.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).billboards.push_back(record);

    // 面積の大きな帯は本体の後に合成する。
    if (ribbonTrail) {
        DrawParticleTrailRibbons(emitter, drawRange, parts, out);
    }
}

} // namespace fbzz::renderer::particle_draw
