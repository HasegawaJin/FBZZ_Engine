/// @file    ParticlePass.cpp
/// @brief   パーティクルの描画パス。エミッターを優先度と距離で並べ、CPU / GPU の描画へ振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include "ParticleDrawInternal.hpp"
#include "../GeometryPipelineRequests.hpp"
#include <Graphics/Features/Geometry/Effects/ParticlePass.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/Features/Geometry/ViewOcclusion.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <algorithm>
#include <limits>
#include <vector>

namespace fbzz::renderer {
namespace {

void DrawParticleEmitter(const RenderParticleInput& emitter, RenderPassContext& context, particle_draw::ParticlePassScratch& scratch)
{
    constexpr auto LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    if (emitter.layer >= LAYER_MASK_BITS || (context.cullingMask & (uint32_t{1} << emitter.layer)) == 0) {
        return;
    }
    if (emitter.drawCount <= 0) {
        if (emitter.gpu && emitter.simulate) {
            particle_draw::TickGpuEmitter(emitter, {}, context, false);
        }
        return;
    }

    ++context.statsTotalObjects;
    const float boundsRadius = emitter.boundsRadius > 0.0f
        ? emitter.boundsRadius + (std::max)(context.cullingBoundsPadding, 0.0f) : 0.0f;
    if (IsViewOccluded(context, emitter.boundsCenter, boundsRadius)) {
        ++context.statsOcclusionCulled;
        ++context.statsParticleCulled;
        if (emitter.gpu) {
            particle_draw::TickGpuEmitter(emitter, {}, context, false);
        }
        return;
    }

    auto constants = emitter.constants;
    constants.screenWidth = static_cast<float>(context.width);
    constants.screenHeight = static_cast<float>(context.height);
    context.resources.Update(emitter.runtime.renderCB, &constants, sizeof(constants));

    if (emitter.gpu) {
        particle_draw::RecaptureDistortionSource(emitter, context, scratch);
        particle_draw::TickGpuEmitter(emitter, scratch.sceneColor, context);
        return;
    }
    particle_draw::DrawCpuParticleEmitter(emitter, context, scratch);
}

} // namespace

void ExecuteParticlePass(RenderPassContext& context)
{
    auto& draws = context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    draws.billboards.clear();
    draws.gpu.clear();
    const auto snapshot = context.renderInputs;
    draws.snapshot = snapshot;
    draws.frame = context.resources.Lifetime().FrameStamp();
    draws.resourceEpoch = context.resources.Lifetime().CurrentEpoch();
    if (!snapshot || !context.handles.particleShader.IsValid() || !context.handles.particleIB.IsValid()) {
        return;
    }

    const auto& emitters = snapshot->View().particles;
    particle_draw::ParticlePassScratch scratch;
    const bool needsSceneColor = std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) {
        return emitter.drawCount > 0 && emitter.runtime.material.distortion;
    });
    if (needsSceneColor) {
        scratch.sceneColor = particle_draw::CaptureParticleSceneColor(context);
    }

    // 現カメラでも順序が正しければ直接描く。別カメラで再生するときも同順位の入力順は保つ。
    const auto cameraPosition = context.camera.m_position;
    const auto emitterBefore = [cameraPosition](const RenderParticleInput& left, const RenderParticleInput& right) {
        if (left.priority != right.priority) {
            return left.priority < right.priority;
        }
        return (left.position - cameraPosition).LengthSq() > (right.position - cameraPosition).LengthSq();
    };
    if (std::is_sorted(emitters.begin(), emitters.end(), emitterBefore)) {
        for (const auto& emitter : emitters) {
            DrawParticleEmitter(emitter, context, scratch);
        }
        return;
    }

    std::vector<const RenderParticleInput*> order;
    order.reserve(emitters.size());
    for (const auto& emitter : emitters) {
        order.push_back(&emitter);
    }
    std::stable_sort(order.begin(), order.end(), [&](const auto* left, const auto* right) {
        return emitterBefore(*left, *right);
    });
    for (const auto* emitter : order) {
        DrawParticleEmitter(*emitter, context, scratch);
    }
}

void ParticlePass::RequestPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx) const
{
    if (!ctx.renderInputs || ctx.renderInputs->View().particles.empty()) {
        return;
    }
    const auto& h = ctx.handles;
    auto& particles = ctx.resources.Lifetime().AcquireOwnedSystem<ParticleResources>();
    const auto hdr = ctx.resourceRegistry.Target(resname::HDR);
    const auto request = [&](ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> state) {
        if (hdr.IsValid()) {
            RequestDrawPipeline(sink, shader, state, hdr);
        }
    };
    constexpr auto LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    bool distortion = false;
    for (const auto& emitter : ctx.renderInputs->View().particles) {
        if (emitter.layer >= LAYER_MASK_BITS || (ctx.cullingMask & (uint32_t{1} << emitter.layer)) == 0
            || emitter.drawCount <= 0) {
            continue;
        }
        distortion = distortion || emitter.runtime.material.distortion;
        const auto& custom = emitter.runtime.customShader;
        if (emitter.gpu) {
            if (emitter.settings.meshParticle) {
                request(h.particleGpuMeshShader, h.meshTrailPSO);
                continue;
            }
            request(custom.IsValid() ? custom : h.particleGpuShader,
                    particle_draw::SelectParticlePSO(emitter, h.particleGpuPSO, h.particleGpuAlphaPSO, h.particleGpuPremultipliedPSO));
            continue;
        }
        const auto state = particle_draw::SelectParticlePSO(emitter, h.particlePSO, h.particleAlphaPSO, h.particlePremultipliedPSO);
        request(custom.IsValid() ? custom : h.particleShader, state);
        // インスタンス描画用のレコードを借りられたときだけ使う専用シェーダー。借りられなければ頂点バッファの描画へ戻る。
        if (!custom.IsValid() && emitter.runtime.material.selfShadowStrength <= 0.0f) {
            request(particles.particleCpuInstanceShader, state);
        }
        if (emitter.runtime.material.selfShadowStrength > 0.0f && h.particleSelfShadowRT.IsValid()) {
            RequestDrawPipeline(sink, h.particleSelfShadowShader, h.particlePSO, h.particleSelfShadowRT);
        }
        const auto& trail = emitter.settings.trail;
        if (trail.trailEnabled && trail.trailRibbon) {
            request(h.trailShader, h.trailPSO);
        }
    }
    if (distortion) {
        // 屈折元の退避 (CaptureParticleSceneColor)。退避先は Execute の中で初めて作られる。
        auto& copyShader = ctx.resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
        if (!ctx.resources.Get(copyShader)) {
            copyShader = ctx.resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
        }
        RequestDrawPipelineWithLayout(sink, copyShader, h.postprocPSO, particle_draw::DefaultColorTargetLayout());
    }
}

void ParticlePass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Read(resname::DECAL_DEPTH).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP)
           .Read(resname::LIGHT_COOKIE_ATLAS).ReadWrite(resname::HDR)
           .WriteBlackboard(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticlePass::Execute(PassResources&, RenderPassContext& ctx)
{
    ExecuteParticlePass(ctx);
}
}
