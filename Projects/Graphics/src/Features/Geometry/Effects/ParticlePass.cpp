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
#include <Graphics/Frame/Passes/RenderPassOutputs.hpp>

namespace fbzz::renderer {
namespace {

void DrawParticleEmitter(const RenderParticleInput& emitter, const RenderViewInputs& context, RenderPassOutputs& out, particle_draw::ParticlePassScratch& scratch)
{
    // エミッター (粒子の発生源) 1 つを描く関数。レイヤー・カリング・描画数を確かめ、定数を更新して、GPU 粒子なら GPU 経路へ、CPU 粒子なら CPU 経路へ振り分ける。
    // このビューのカリングマスクに含まれないレイヤーのエミッターは描かない。
    constexpr auto LAYER_MASK_BITS = std::numeric_limits<uint32_t>::digits;
    if (emitter.layer >= LAYER_MASK_BITS || (context.cullingMask & (uint32_t{1} << emitter.layer)) == 0) {
        return;
    }
    // 描く粒子が無くても、GPU 粒子は動きだけ進める。
    if (emitter.drawCount <= 0) {
        if (emitter.gpu && emitter.simulate) {
            particle_draw::TickGpuEmitter(emitter, {}, context, out, false);
        }
        return;
    }

    ++out.statsTotalObjects;
    // エミッターの境界球が、他の物体に隠れて見えない (遮蔽カリング) なら描かない。ただし GPU 粒子は動きだけ進める。
    const float boundsRadius = emitter.boundsRadius > 0.0f
        ? emitter.boundsRadius + (std::max)(context.cullingBoundsPadding, 0.0f) : 0.0f;
    if (IsViewOccluded(context, emitter.boundsCenter, boundsRadius)) {
        ++out.statsOcclusionCulled;
        ++out.statsParticleCulled;
        if (emitter.gpu) {
            particle_draw::TickGpuEmitter(emitter, {}, context, out, false);
        }
        return;
    }

    // エミッターの描画用定数に画面の大きさを入れて、GPU の定数バッファーを更新する。
    auto constants = emitter.constants;
    constants.screenWidth = static_cast<float>(context.width);
    constants.screenHeight = static_cast<float>(context.height);
    context.resources.Update(emitter.runtime.renderCB, &constants, sizeof(constants));

    if (emitter.gpu) {
        particle_draw::RecaptureDistortionSource(emitter, context, scratch);
        particle_draw::TickGpuEmitter(emitter, scratch.sceneColor, context, out);
        return;
    }
    particle_draw::DrawCpuParticleEmitter(emitter, context, out, scratch);
}

} // namespace

void ExecuteParticlePass(const RenderViewInputs& context, RenderPassOutputs& out)
{
    // パーティクル (粒子) を HDR バッファーへ描くパス。不透明な物体の後、透明物として描かれる。
    // 最初に、後続のパス (反応マスクや重なり表示) が同じ描画を再現できるよう、描画記録の置き場 (ブラックボード) を初期化する。
    auto& draws = context.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    draws.billboards.clear();
    draws.gpu.clear();
    const auto snapshot = context.renderInputs;
    draws.snapshot = snapshot;
    draws.frame = context.resources.Lifetime().FrameStamp();
    draws.resourceEpoch = context.resources.Lifetime().CurrentEpoch();
    // 粒子用のシェーダーかインデックスバッファーが無ければ、何も描かない。
    if (!snapshot || !context.handles.particleShader.IsValid() || !context.handles.particleIB.IsValid()) {
        return;
    }

    const auto& emitters = snapshot->View().particles;
    particle_draw::ParticlePassScratch scratch;
    // 屈折 (背景を歪める) 材質のエミッターがあれば、先に画面の色をコピーしておく。
    const bool needsSceneColor = std::any_of(emitters.begin(), emitters.end(), [](const auto& emitter) {
        return emitter.drawCount > 0 && emitter.runtime.material.distortion;
    });
    if (needsSceneColor) {
        scratch.sceneColor = particle_draw::CaptureParticleSceneColor(context);
    }

    // 現カメラでも順序が正しければ直接描く。別カメラで再生するときも同順位の入力順は保つ。
    // 描画順を決める比較関数。優先度が低い方から、同じ優先度ならカメラから遠い方から先に描く。透明物は奥から描くため。
    const auto cameraPosition = context.camera.m_position;
    const auto emitterBefore = [cameraPosition](const RenderParticleInput& left, const RenderParticleInput& right) {
        if (left.priority != right.priority) {
            return left.priority < right.priority;
        }
        return (left.position - cameraPosition).LengthSq() > (right.position - cameraPosition).LengthSq();
    };
    // すでにこの順に並んでいれば、並べ替えずにそのまま描く。
    if (std::is_sorted(emitters.begin(), emitters.end(), emitterBefore)) {
        for (const auto& emitter : emitters) {
            DrawParticleEmitter(emitter, context, out, scratch);
        }
        return;
    }

    // 並んでいなければ、入力の配列は動かさずに、ポインターの表を並べ替えて描く。同じ順位は元の順序を保つ (stable_sort)。
    std::vector<const RenderParticleInput*> order;
    order.reserve(emitters.size());
    for (const auto& emitter : emitters) {
        order.push_back(&emitter);
    }
    std::stable_sort(order.begin(), order.end(), [&](const auto* left, const auto* right) {
        return emitterBefore(*left, *right);
    });
    for (const auto* emitter : order) {
        DrawParticleEmitter(*emitter, context, out, scratch);
    }
}

void ParticlePass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // パーティクルで使う PSO を、描画前に作らせる関数。エミッターごとに使うシェーダーと PSO の組み合わせを調べて依頼する。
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
        // GPU 粒子は、メッシュ粒子ならメッシュ用、そうでなければ GPU 用のシェーダーを依頼する。
        if (emitter.gpu) {
            if (emitter.settings.meshParticle) {
                request(h.particleGpuMeshShader, h.meshTrailPSO);
                continue;
            }
            request(custom.IsValid() ? custom : h.particleGpuShader,
                    particle_draw::SelectParticlePSO(emitter, h.particleGpuPSO, h.particleGpuAlphaPSO, h.particleGpuPremultipliedPSO));
            continue;
        }
        // CPU 粒子の PSO を選び、シェーダーと組み合わせて依頼する。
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

void ParticlePass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // パーティクルが読むもの (デカールの深度・影・ライト Cookie) と、読み書きするもの (HDR)、描画記録の書き込みを宣言する。
    builder.Read(resname::DECAL_DEPTH).Read(resname::SHADOW_MAP).Read(resname::PUNCTUAL_SHADOW_MAP)
           .Read(resname::LIGHT_COOKIE_ATLAS).ReadWrite(resname::HDR)
           .WriteBlackboard(bbkey::PARTICLE_VIEW_DRAWS);
}

void ParticlePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs& out)
{
    // パス実行の入口。実処理は ExecuteParticlePass に任せる。
    ExecuteParticlePass(ctx, out);
}
}
