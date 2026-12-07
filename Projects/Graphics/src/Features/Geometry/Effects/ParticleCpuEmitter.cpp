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
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleBillboards.hpp>

namespace fbzz::renderer::particle_draw {
namespace {

/// @brief 描画順の板のデータを、色と後続パスが参照するバッファへ 1 回だけ転送する。
/// @return 資源の確保に失敗した場合は空の描画記録。
ParticleViewDraws::Billboard UploadCpuParticleBillboards(RenderPassContext& context,
    const RenderParticleInput& emitter, ParticleDrawRange particles, const math::Vector4& trailTint,
    ParticlePassScratch& scratch)
{
    auto& resources = context.resources;
    auto& particleOwner = resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    const auto& trail = emitter.settings.trail;
    ParticleViewDraws::Billboard record{.bindings = ReadParticleBindings(emitter)};
    const bool canDrawInstances = !emitter.runtime.customShader.IsValid()
        && emitter.runtime.material.selfShadowStrength <= 0.0f
        && particleOwner.particleCpuInstanceShader.IsValid() && particleOwner.particleCpuInstanceReactiveShader.IsValid()
        && (!context.settings.particleOverdrawView || particleOwner.particleCpuInstanceOverdrawShader.IsValid());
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

void DrawCpuParticleEmitter(const RenderParticleInput& emitter, RenderPassContext& context, ParticlePassScratch& scratch)
{
    const ParticleDrawRange particles = OrderParticlesForDraw(emitter.runtime.particles,
        static_cast<std::size_t>(emitter.drawCount), emitter.settings.sortMode, context.camera.m_position, scratch.ordering);
    if (particles.Size() == 0) {
        return;
    }

    const auto& handles = context.handles;
    const auto pipelineState = SelectParticlePSO(
        emitter, handles.particlePSO, handles.particleAlphaPSO, handles.particlePremultipliedPSO);
    if (!pipelineState.IsValid() || !emitter.runtime.texture.IsValid()) {
        return;
    }

    const auto& trail = emitter.settings.trail;
    const bool ribbonTrail = trail.trailEnabled && trail.trailRibbon;
    const auto trailTint = trail.trailEnabled && !ribbonTrail
        ? ParticleSrgbToLinear(trail.trailColorTint) : trail.trailColorTint;
    const auto record = UploadCpuParticleBillboards(context, emitter, particles, trailTint, scratch);
    if (record.quadCount == 0) {
        return;
    }

    // 自己影には、色パスへ渡すのと同じ頂点を光源から描き直して使う。
    RecaptureDistortionSource(emitter, context, scratch);
    const bool selfShadowReady = emitter.runtime.material.selfShadowStrength > 0.0f
        && PrepareParticleSelfShadowTarget(context, scratch.selfShadowCleared);
    if (selfShadowReady) {
        AccumulateParticleSelfShadowDensity(emitter, record.quadCount, record.vertexBuffer, context);
    }

    auto shader = emitter.runtime.customShader.IsValid() ? emitter.runtime.customShader : handles.particleShader;
    if (record.instances.IsValid()) {
        shader = context.resources.Lifetime().AcquireOwnedSystem<ParticleResources>().particleCpuInstanceShader;
    }
    auto draw = MakeParticleBillboardDraw(record, handles, shader, pipelineState);
    BindParticleColorInputs(draw, emitter, scratch.sceneColor, context);
    if (selfShadowReady) {
        draw.textures[srv::PARTICLE_DENSITY] = context.resources.RenderTargets().GetColorTexture(handles.particleSelfShadowRT, 0);
    }
    SubmitCounted(context, draw);
    context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS).billboards.push_back(record);

    // 面積の大きな帯は本体の後に合成する。
    if (ribbonTrail) {
        DrawParticleTrailRibbons(emitter, particles, context);
    }
}

} // namespace fbzz::renderer::particle_draw
