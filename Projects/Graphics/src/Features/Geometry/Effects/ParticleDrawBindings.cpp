/// @file    ParticleDrawBindings.cpp
/// @brief   パーティクル描画の束縛・DrawCall 組み立て・PSO 選択・屈折元の退避。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/Resources/RenderPassHandles.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>

namespace fbzz::renderer::particle_draw {

void BindParticleLighting(DrawCall& dc, const RenderParticleInput& emitter, RenderPassContext& ctx)
{
    auto& h = ctx.handles;
    auto& resources = ctx.resources;
    dc.constantBuffers[cb::LIGHT] = h.lightCB;
    dc.textures[srv::PARTICLE_NEGATIVE]        = emitter.runtime.sixWayNegativeTexture;
    dc.textures[kParticleSixWayAlbedoColorSlot] = emitter.runtime.sixWayAlbedoColorTexture;
    dc.textures[kParticleSixWayEmissionColorSlot] = emitter.runtime.sixWayEmissionColorTexture;
    // b8 + t16: 空の照度 (IBL)。iblIntensity が 0 なら PS は読まずに ambientColor を使う。
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    dc.textures[srv::IBL_IRRADIANCE]       = h.iblIrradiance;
    // b13 + t23: フロクセル霧。粒子の奥行きの霧を逆算するのに使う (無効なら froxelGridZ = 0 で素通り)。
    if (h.froxelFogCB.IsValid()) {
        dc.constantBuffers[cb::FROXEL_FOG] = h.froxelFogCB;
        if (h.froxelIntegrated.IsValid()) {
            dc.textures[srv::FROXEL_FOG] = h.froxelIntegrated;
        }
    }
    if (!emitter.runtime.material.punctualLighting) {
        return;
    }
    if (ctx.Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        dc.constantBuffers[cb::CLUSTER] = h.clusterCB;
        // t29
        dc.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = h.punctualLightBuffer;
        if (UsesClusterLightIndices(ctx.Lighting().clusterLightMode)) {
            // t30
            dc.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = h.clusterIndexBuffer;
        }
    }
    if (h.punctualShadowCB.IsValid()) {
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = h.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
}

ParticleViewDraws::Bindings ReadParticleBindings(const RenderParticleInput& emitter)
{
    return {emitter.runtime.renderCB, emitter.runtime.texture, emitter.runtime.motionVectorTexture};
}

namespace {

void BindParticleInputs(DrawCall& draw, const ParticleViewDraws::Bindings& bindings, const RenderPassHandles& handles)
{
    draw.constantBuffers[cb::CAMERA] = handles.frameCB;
    draw.constantBuffers[kParticleConstantSlot] = bindings.renderCB;
    draw.textures[srv::ALBEDO] = bindings.texture;
}

} // namespace

DrawCall MakeParticleBillboardDraw(const ParticleViewDraws::Billboard& record, const RenderPassHandles& handles,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    DrawCall draw;
    if (record.instances.IsValid()) {
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.instances;
    } else {
        draw.vertexBuffer = record.vertexBuffer;
    }
    draw.indexBuffer = handles.particleIB;
    draw.indexCount = static_cast<uint32_t>(record.quadCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    BindParticleInputs(draw, record.bindings, handles);
    return draw;
}

DrawCall MakeGpuParticleBillboardDraw(const ParticleViewDraws::Gpu& record, const RenderPassHandles& handles,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    draw.vertexCount = static_cast<uint32_t>(record.drawCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.particleBuffer;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = record.sortBuffer;
    BindParticleInputs(draw, record.bindings, handles);
    return draw;
}

void BindParticleColorInputs(DrawCall& draw, const RenderParticleInput& emitter,
    ResourceHandle<TextureTag> sceneColor, RenderPassContext& context)
{
    const auto& runtime = emitter.runtime;
    auto& resources = context.resources;
    draw.constantBuffers[cb::MATERIAL] = runtime.materialParamsCB;
    draw.constantBuffers[cb::SHADOW] = context.handles.shadowCB;
    draw.textures[srv::NORMAL] = runtime.distortionTexture;
    draw.textures[srv::PARTICLE_SCENE_COLOR] = sceneColor;
    draw.textures[srv::PARTICLE_MOTION] = runtime.motionVectorTexture;
    draw.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::DECAL_DEPTH));
    draw.textures[srv::SHADOW] = resources.RenderTargets().GetDepthTexture(context.Res().Target(resname::SHADOW_MAP));
    BindParticleLighting(draw, emitter, context);
}

bool HasCurrentParticleDraws(const RenderPassContext& ctx)
{
    const auto& draws = ctx.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    return ctx.renderInputs && draws.snapshot.lock() == ctx.renderInputs
        && draws.frame == ctx.resources.Lifetime().FrameStamp()
        && draws.resourceEpoch.IsCurrent(ctx.resources);
}

/// @brief blendMode から PSO を選ぶ。CPU/GPU 双方の描画経路で同じ判定を使う
/// @brief (散らすと「CPU では正しいが GPU では加算のまま」という差が生まれる)。
/// @brief distortion は背景色を差し替えるので、加算では画が破綻する。アルファへ倒す。
renderer::ResourceHandle<renderer::PipelineStateTag> SelectParticlePSO(
    const RenderParticleInput& emitter,
    renderer::ResourceHandle<renderer::PipelineStateTag> additivePSO,
    renderer::ResourceHandle<renderer::PipelineStateTag> alphaPSO,
    renderer::ResourceHandle<renderer::PipelineStateTag> premultipliedPSO)
{
    if (emitter.runtime.material.distortion) {
        return alphaPSO;
    }
    switch (emitter.runtime.resolvedBlend) {
    case ParticleBlendMode::Alpha:
        return alphaPSO;
    case ParticleBlendMode::Premultiplied:
        return premultipliedPSO;
    case ParticleBlendMode::Additive:
    default:
        return additivePSO;
    }
}

ResourceHandle<TextureTag> CaptureParticleSceneColor(RenderPassContext& context)
{
    auto& handles = context.handles;
    if (!handles.particleSceneColorRT) {
        return {};
    }
    auto& resources = context.resources;
    auto& target = *handles.particleSceneColorRT;
    auto& shader = resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
    if (!resources.Get(shader)) {
        shader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    }
    (void)target.Ensure(resources, context.width, context.height, 1);
    if (!target.IsValid() || !shader.IsValid()) {
        return {};
    }

    const auto hdrTarget = context.Res().Target(resname::HDR);
    context.commands.SetRenderTarget(target, resources);
    DrawCall copy;
    copy.shader = shader;
    copy.pipelineState = handles.postprocPSO;
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3u;
    copy.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    copy.textures[srv::PARTICLE_SCENE_COLOR] = resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    context.commands.Submit(copy, resources);
    context.commands.SetRenderTarget(hdrTarget, resources);
    return resources.RenderTargets().GetColorTexture(target, 0);
}

void RecaptureDistortionSource(const RenderParticleInput& emitter, RenderPassContext& context, ParticlePassScratch& scratch)
{
    // 屈折元は描画直前までの HDR。全画面コピーの回数を制限して描画負荷を抑える。
    constexpr int MAX_DISTORTION_RECAPTURES = 3;
    if (!emitter.runtime.material.distortion || scratch.recaptureCount >= MAX_DISTORTION_RECAPTURES) {
        return;
    }
    ++scratch.recaptureCount;
    scratch.sceneColor = CaptureParticleSceneColor(context);
}

/// @brief SizedRenderTarget::Ensure(..., 1) が作る描画先 (RGBA16F・深度付き・色面 1) と同じ構成。
/// @note 粒子の屈折元・反応マスク・重なり計数の描画先は、初回フレームでは Execute の中で初めて作られる。
PipelineTargetLayout DefaultColorTargetLayout()
{
    return PipelineTargetLayout::FromDesc(RenderTargetDesc{});
}

} // namespace fbzz::renderer::particle_draw
