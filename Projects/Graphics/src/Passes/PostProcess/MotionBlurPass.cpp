/// @file    MotionBlurPass.cpp
/// @brief   モーションブラー — 各ピクセルの移動量ぶんサンプルを積算してブレを表現する Compute パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note 移動量の出どころは 2 つある:
/// @note 1. VelocityPass が描いたモーションベクター (t26) — カメラとオブジェクト両方の動き
/// @note 2. 深度 + prevViewProjection の再投影 — カメラの動きだけ。1 が無い画素の穴埋め
/// @note 判定はシェーダー側で行う (velocity.b が書き込み済みフラグ)。
#include <Graphics/Renderer/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Passes/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Pipeline/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Pipeline/Passes/RenderPassContext.hpp>
#include <Graphics/Renderer/Commands/ComputeCall.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

void ExecuteMotionBlurPass(RenderPassContext& ctx)
{
    auto& r       = ctx.renderer;
    auto& resources = ctx.resources;
    auto& h       = ctx.handles;
    const auto& mb = ctx.settings.motionBlur;

    if (!mb.enabled ||
        !h.motionBlurShader.IsValid() || !h.motionBlurResult.IsValid()) {
        return;
    }

    // 深度バッファ(t7)をサンプルしてピクセルのワールド位置を復元し、前フレームの
    // ViewProjection 行列で再投影してモーションベクトルを計算する。ベクトル方向に
    // motionBlurSamples 点を中心対称サンプルして UAV_MOTION_BLUR(u5) に書く。
    renderer::ComputeCall mbDC;
    mbDC.shader             = h.motionBlurShader;
    // b0: CameraConstants (invViewProjection)
    mbDC.constantBuffers[cb::CAMERA] = h.frameCB;
    // b8: motionBlurStrength, motionBlurSamples, prevViewProjection
    mbDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    // t5: 現フレーム HDR カラー
    mbDC.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
    // t7: シーン深度からワールド位置を復元して再投影する。Terrain を含む完全な
    // 不透明深度（hdrRT）を読む。GBuffer depth には地形が無く、地形ピクセルの速度が誤って
    // 算出されてモーションブラーが破綻するため、Deferred でも hdrRT を使う。
    mbDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    // t26: モーションベクター。VelocityPass が動かなかったフレームは無効ハンドルのままで、
    // シェーダーは B=0 を読んで深度再投影へフォールバックする。
    if (ctx.Res().Blackboard(bbkey::VELOCITY_WRITTEN) && ctx.Res().Target(resname::VELOCITY).IsValid()) {
        mbDC.srvInputs[srv::VELOCITY]  = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::VELOCITY), 0);
    }
    // u5: UAV_MOTION_BLUR
    mbDC.uavOutputs[uav::MOTION_BLUR]      = h.motionBlurResult;
    mbDC.dispatchX          = (ctx.width  + 7) / 8;
    mbDC.dispatchY          = (ctx.height + 7) / 8;
    mbDC.dispatchZ          = 1;
    r.Dispatch(mbDC, resources);
}

void MotionBlurPass::Setup(PassBuilder& builder, const RenderPassContext&) const
{
    builder.Write(resname::MOTION_BLUR_RESULT).ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::VELOCITY_WRITTEN);
    // 速度の生成を省くビューでは深度再投影を使う。
    if (m_readsVelocity) {
        builder.Read(resname::VELOCITY);
    }
}

void MotionBlurPass::Execute(PassResources&, RenderPassContext& context)
{
    ExecuteMotionBlurPass(context);
}

} // namespace fbzz::renderer
