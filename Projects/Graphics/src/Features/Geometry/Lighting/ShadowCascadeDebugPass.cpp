/// @file    ShadowCascadeDebugPass.cpp
/// @brief   深度から復元した位置でカスケードを選び、その色を HDR へ掛ける。
/// @author  Hasegawa Jin
/// @date    2026-12-30
#include <Graphics/Features/Geometry/Lighting/ShadowCascadeDebugPass.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/RHI/IRenderer.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

namespace fbzz::renderer {

bool ShadowCascadeDebugPass::IsEnabled(const Plan& plan) const
{
    // 範囲を分けていない (カスケードが 1 つの) ときは、塗り分ける境目が無い。
    return plan.shadow.debugVisualizeCascades && plan.shadow.cascadeCount > 1;
}

void ShadowCascadeDebugPass::Setup(PassBuilder& builder, const Plan&) const
{
    // HDR の色と深度を読み、作業用の画像へ色を掛けた結果を描いてから、HDR へ写し戻す。
    builder.Write(resname::CASCADE_DEBUG).ReadWrite(resname::HDR);
}

void ShadowCascadeDebugPass::Run(PassResources& passResources, const Inputs& in, RenderPassOutputs&)
{
    auto& renderer = in.core.Commands();
    auto& resources = in.core.Resources();

    // シェーダーは診断を有効にしたときだけ読む。持ち主へ書き戻すので、書き込める参照で取る。
    auto& shadow = resources.Lifetime().AcquireOwnedSystem<ShadowResources>();
    if (!resources.Get(shadow.cascadeDebugShader)) {
        shadow.cascadeDebugShader = resources.Shaders().Load("Assets/Shaders/Debug/ShadowCascadeDebug.hlsl");
    }
    if (!shadow.cascadeDebugShader.IsValid()) {
        return;
    }

    const auto hdr = passResources.Target(resname::HDR);
    const auto tinted = passResources.Target(resname::CASCADE_DEBUG);

    // HDR を読みながら HDR へは書けないため、色を掛けた結果は作業用の画像へ描く。
    renderer.SetRenderTarget(tinted, resources);
    DrawCall tint;
    tint.shader = shadow.cascadeDebugShader;
    tint.pipelineState = in.common.postprocPSO;
    tint.vertexCount = 3;
    tint.constantBuffers[cb::CAMERA] = in.common.frameCB;
    tint.constantBuffers[cb::SHADOW] = shadow.shadowCB;
    tint.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(hdr, 0);
    tint.textures[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(hdr);
    renderer.Submit(tint, resources);

    // 後ろの半透明・ポスト処理は HDR を読むので、結果を HDR へ写し戻す。
    renderer.SetRenderTarget(hdr, resources);
    DrawCall copy;
    copy.shader = in.common.copyColorShader;
    copy.pipelineState = in.common.postprocPSO;
    copy.vertexCount = 3;
    copy.textures[srv::POST_COLOR] = resources.RenderTargets().GetColorTexture(tinted, 0);
    renderer.Submit(copy, resources);
}

FBZZ_DEFINE_PASS_WITH(ShadowCascadeDebugPass, FBZZ_GRAPHICS_API);
}
