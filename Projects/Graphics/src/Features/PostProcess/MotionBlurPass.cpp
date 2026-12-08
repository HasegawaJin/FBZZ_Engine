/// @file    MotionBlurPass.cpp
/// @brief   モーションブラー — タイルの支配的な速度の向きに標本を並べ、手前と奥を比べて混ぜる Compute パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note 移動量の出どころは 2 つある:
/// @note 1. VelocityPass が描いたモーションベクター (t26) — カメラとオブジェクト両方の動き
/// @note 2. 深度 + prevViewProjection の再投影 — カメラの動きだけ。1 が無い画素の穴埋め
/// @note 判定はシェーダー側で行う (velocity.b が書き込み済みフラグ)。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {
namespace {
/// MotionBlur.cs.hlsl の numthreads と TILE_SIZE に一致させる、1 グループが受け持つタイルの一辺 [px]。
constexpr uint32_t MOTION_BLUR_TILE_SIZE = 16;
} // namespace

void ExecuteMotionBlurPass(RenderPassContext& ctx)
{
    auto& r       = ctx.commands;
    auto& resources = ctx.resources;
    auto& h       = ctx.handles;
    const auto& mb = ctx.settings.motionBlur;

    if (!mb.enabled ||
        !h.motionBlurShader.IsValid() || !h.motionBlurResult.IsValid()) {
        return;
    }

    // 1 グループが 16×16 画素のタイルを受け持つ。グループ内でタイルの周りの速度を見回して支配的な速度を求め、
    // 各画素はその向きに motionBlurSamples 点を並べ、深度で手前と奥を比べて UAV_MOTION_BLUR(u5) に書く。
    // 速度の無い画素は深度バッファ(t7)からワールド位置を復元し、前フレームの ViewProjection 行列で再投影する。
    // @see https://casual-effects.com/research/McGuire2012Blur/index.html
    //      McGuire et al., "A Reconstruction Filter for Plausible Motion Blur", I3D 2012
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
    mbDC.dispatchX          = (ctx.width  + MOTION_BLUR_TILE_SIZE - 1) / MOTION_BLUR_TILE_SIZE;
    mbDC.dispatchY          = (ctx.height + MOTION_BLUR_TILE_SIZE - 1) / MOTION_BLUR_TILE_SIZE;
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
