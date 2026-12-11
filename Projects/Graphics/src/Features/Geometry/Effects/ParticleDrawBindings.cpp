/// @file    ParticleDrawBindings.cpp
/// @brief   パーティクル描画の束縛・DrawCall 組み立て・PSO 選択・屈折元の退避。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "ParticleDrawInternal.hpp"
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Passes/Blackboard/ParticleBlackboardKeys.hpp>
#include <Graphics/RHI/Materials/Material.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/Frame/Constants/CameraConstantsCB.hpp>
#include <Graphics/Features/Geometry/Lighting/ShadowResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Features/Geometry/Effects/ParticleResources.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Geometry/Lighting/ClusterLightResources.hpp>
#include <Graphics/Features/PostProcess/FroxelFogResources.hpp>

namespace fbzz::renderer::particle_draw {

void BindParticleLighting(DrawCall& dc, const RenderParticleInput& emitter, const GeometryDrawParts& parts)
{
    // 粒子の描画命令へ、ライティングに必要なものを割り当てる関数。ライトの定数、six-way ライティング (6 方向の照明をテクスチャで持つ方式) のテクスチャ、IBL、フロクセル霧、点光源とその影を束縛する。
    const auto& common = parts.visibility.core.Owner<CommonRenderResources>();
    auto& resources = parts.visibility.core.Resources();
    dc.constantBuffers[cb::LIGHT] = common.lightCB;
    dc.textures[srv::PARTICLE_NEGATIVE]        = emitter.runtime.sixWayNegativeTexture;
    dc.textures[kParticleSixWayAlbedoColorSlot] = emitter.runtime.sixWayAlbedoColorTexture;
    dc.textures[kParticleSixWayEmissionColorSlot] = emitter.runtime.sixWayEmissionColorTexture;
    // b8 + t16: 空の照度 (IBL)。iblIntensity が 0 なら PS は読まずに ambientColor を使う。
    dc.constantBuffers[cb::ADVANCED_GRAPHICS] = parts.view.advancedGraphicsCB;
    dc.textures[srv::IBL_IRRADIANCE]       = parts.environment.iblIrradiance;
    // b13 + t23: フロクセル霧。粒子の奥行きの霧を逆算するのに使う (無効なら froxelGridZ = 0 で素通り)。
    const auto froxelFogCB = parts.visibility.core.Owner<FroxelFogResources>().froxelFogCB;
    if (froxelFogCB.IsValid()) {
        dc.constantBuffers[cb::FROXEL_FOG] = froxelFogCB;
        const auto froxelIntegrated = parts.view.froxelIntegrated;
        if (froxelIntegrated.IsValid()) {
            dc.textures[srv::FROXEL_FOG] = froxelIntegrated;
        }
    }
    // 点光源のライティングを使わない材質は、ここで終わる。
    if (!emitter.runtime.material.punctualLighting) {
        return;
    }
    // クラスタライト方式のときは、クラスタの定数と点光源の配列、(必要なら) クラスタごとのライト番号の表を渡す。
    if (parts.visibility.core.PassInputs().Lighting().clusterLightMode != ClusterLightMode::Legacy) {
        dc.constantBuffers[cb::CLUSTER] = parts.visibility.core.Owner<ClusterLightResources>().clusterCB;
        // t29
        dc.psBuffers[PixelBufferIndex(srv::PUNCTUAL_LIGHTS)]       = parts.view.punctualLightBuffer;
        if (UsesClusterLightIndices(parts.visibility.core.PassInputs().Lighting().clusterLightMode)) {
            // t30
            dc.psBuffers[PixelBufferIndex(srv::CLUSTER_INDICES)]   = parts.visibility.core.Owner<ClusterLightResources>().clusterIndexBuffer;
        }
    }
    // 点光源の影の定数と、影のテクスチャ、ライト Cookie のアトラスを渡す。
    const auto& shadow = parts.visibility.core.Owner<ShadowResources>();
    if (shadow.punctualShadowCB.IsValid()) {
        dc.constantBuffers[cb::PUNCTUAL_SHADOW] = shadow.punctualShadowCB;
        dc.textures[srv::PUNCTUAL_SHADOW]        = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::PUNCTUAL_SHADOW_MAP));
        dc.textures[srv::LIGHT_COOKIE]        = resources.RenderTargets().GetColorTexture(parts.visibility.core.Res().Target(resname::LIGHT_COOKIE_ATLAS), 0);
    }
}

ParticleViewDraws::Bindings ReadParticleBindings(const RenderParticleInput& emitter)
{
    // 粒子の描画に必要なバインディング (描画用の定数バッファー・テクスチャ・速度のテクスチャ) を、エミッターから取り出す。後続のパスが同じ内容で描き直せるよう、描画記録に残す形にする。
    return {emitter.runtime.renderCB, emitter.runtime.texture, emitter.runtime.motionVectorTexture};
}

namespace {

void BindParticleInputs(DrawCall& draw, const ParticleViewDraws::Bindings& bindings, const ViewCore& core)
{
    // 全粒子の描画に共通する束縛 (カメラ定数・粒子の描画定数・テクスチャ) を割り当てる。
    draw.constantBuffers[cb::CAMERA] = core.Owner<CommonRenderResources>().frameCB;
    draw.constantBuffers[kParticleConstantSlot] = bindings.renderCB;
    draw.textures[srv::ALBEDO] = bindings.texture;
}

} // namespace

DrawCall MakeParticleBillboardDraw(const ParticleViewDraws::Billboard& record, const ViewCore& core,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    // CPU 粒子の板の描画命令を作る。インスタンスならインスタンスのバッファー、頂点なら頂点バッファーを使う。
    // インデックスバッファーは全粒子で共通で、板 1 枚につき 6 個のインデックス (三角形 2 つ) で描く。
    DrawCall draw;
    if (record.instances.IsValid()) {
        draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.instances;
    } else {
        draw.vertexBuffer = record.vertexBuffer;
    }
    draw.indexBuffer = core.Owner<ParticleResources>().particleIB;
    draw.indexCount = static_cast<uint32_t>(record.quadCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    BindParticleInputs(draw, record.bindings, core);
    return draw;
}

DrawCall MakeGpuParticleBillboardDraw(const ParticleViewDraws::Gpu& record, const ViewCore& core,
    ResourceHandle<ShaderTag> shader, ResourceHandle<PipelineStateTag> pipelineState)
{
    // GPU 粒子の描画命令を作る。頂点バッファーは使わず、粒子のバッファーとソート結果のバッファーをシェーダーが直接読み、頂点番号から板の角を割り出す。
    // 頂点数は 粒子数 x 6。
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = pipelineState;
    draw.vertexCount = static_cast<uint32_t>(record.drawCount) * BILLBOARD_TRIANGLE_VERTICES;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER0)] = record.particleBuffer;
    draw.vsBuffers[VertexBufferIndex(vsSlot::BUFFER1)] = record.sortBuffer;
    BindParticleInputs(draw, record.bindings, core);
    return draw;
}

void BindParticleColorInputs(DrawCall& draw, const RenderParticleInput& emitter,
    ResourceHandle<TextureTag> sceneColor, const GeometryDrawParts& parts)
{
    // 色を描くパス専用の束縛を足す。材質の定数、影、屈折用の法線、画面の色 (HDR の退避)、速度、深度、影のテクスチャを渡し、ライティングも束縛する。
    const auto& runtime = emitter.runtime;
    auto& resources = parts.visibility.core.Resources();
    draw.constantBuffers[cb::MATERIAL] = runtime.materialParamsCB;
    draw.constantBuffers[cb::SHADOW] = parts.visibility.core.Owner<ShadowResources>().shadowCB;
    draw.textures[srv::NORMAL] = runtime.distortionTexture;
    draw.textures[srv::PARTICLE_SCENE_COLOR] = sceneColor;
    draw.textures[srv::PARTICLE_MOTION] = runtime.motionVectorTexture;
    draw.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::DECAL_DEPTH));
    draw.textures[srv::SHADOW] = resources.RenderTargets().GetDepthTexture(parts.visibility.core.Res().Target(resname::SHADOW_MAP));
    BindParticleLighting(draw, emitter, parts);
}

bool HasCurrentParticleDraws(const ViewCore& core)
{
    // ブラックボードの粒子描画記録が、今のシーン・フレーム・リソースの世代のものかを調べる。古い記録を使わないための確認。
    const auto& draws = core.Res().Blackboard(bbkey::PARTICLE_VIEW_DRAWS);
    const auto& renderInputs = core.PassInputs().renderInputs;
    return renderInputs && draws.snapshot.lock() == renderInputs
        && draws.frame == core.Resources().Lifetime().FrameStamp()
        && draws.resourceEpoch.IsCurrent(core.Resources());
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
    // 屈折 (背景を歪める) する材質は、背景の色を差し替えるので、加算では絵が破綻する。そのためアルファブレンドにする。それ以外は、材質のブレンド方式に従う。CPU と GPU の描画経路で同じ判定を使うため、この関数にまとめている。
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

ResourceHandle<TextureTag> CaptureParticleSceneColor(const GeometryDrawParts& parts, renderer::SizedRenderTarget& target)
{
    // 屈折する粒子のために、今までに描いた HDR の色を別のテクスチャへコピーする関数。粒子が背景を歪めて見せる際に、同じテクスチャを読みながら書くことはできないためコピーが要る。
    auto& resources = parts.visibility.core.Resources();
    auto& shader = resources.Lifetime().AcquireOwnedSystem<CommonRenderResources>().copyColorShader;
    if (!resources.Get(shader)) {
        shader = resources.Shaders().Load("Assets/Shaders/PostProcess/Color/CopyColor.hlsl");
    }
    // コピー先のレンダーターゲットを、画面と同じ大きさで用意する。
    (void)target.Ensure(resources, parts.visibility.core.Layout().width, parts.visibility.core.Layout().height, 1);
    if (!target.IsValid() || !shader.IsValid()) {
        return {};
    }

    const auto hdrTarget = parts.visibility.core.Res().Target(resname::HDR);
    parts.visibility.core.Commands().SetRenderTarget(target, resources);
    // 全画面三角形 (頂点 3 つ) でコピーする。コピー後は描画先を HDR に戻す。
    DrawCall copy;
    copy.shader = shader;
    copy.pipelineState = parts.visibility.core.Owner<CommonRenderResources>().postprocPSO;
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3u;
    copy.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    copy.textures[srv::PARTICLE_SCENE_COLOR] = resources.RenderTargets().GetColorTexture(hdrTarget, 0);
    parts.visibility.core.Commands().Submit(copy, resources);
    parts.visibility.core.Commands().SetRenderTarget(hdrTarget, resources);
    return resources.RenderTargets().GetColorTexture(target, 0);
}

void RecaptureDistortionSource(const RenderParticleInput& emitter, const GeometryDrawParts& parts, ParticlePassScratch& scratch)
{
    // 屈折する材質のときに、HDR のコピーを取り直す関数。全画面のコピーは重いので、回数の上限を 3 回にしている。
    // 屈折元は描画直前までの HDR。全画面コピーの回数を制限して描画負荷を抑える。
    constexpr int MAX_DISTORTION_RECAPTURES = 3;
    if (!emitter.runtime.material.distortion || scratch.recaptureCount >= MAX_DISTORTION_RECAPTURES) {
        return;
    }
    ++scratch.recaptureCount;
    scratch.sceneColor = CaptureParticleSceneColor(parts, scratch.sceneColorTarget);
}

} // namespace fbzz::renderer::particle_draw
