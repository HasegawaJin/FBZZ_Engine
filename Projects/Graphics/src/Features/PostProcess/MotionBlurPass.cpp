/// @file    MotionBlurPass.cpp
/// @brief   モーションブラー — タイルの支配的な速度の向きに標本を並べ、手前と奥を比べて混ぜる Compute パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note 移動量の出どころは 2 つある:
/// @note 1. VelocityPass が描いたモーションベクター (t26) — カメラとオブジェクト両方の動き
/// @note 2. 深度 + prevViewProjection の再投影 — カメラの動きだけ。1 が無い画素の穴埋め
/// @note 判定はシェーダー側で行う (velocity.b が書き込み済みフラグ)。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {
namespace {
/// MotionBlur.cs.hlsl の numthreads と TILE_SIZE に一致させる、1 グループが受け持つタイルの一辺 [px]。
constexpr uint32_t MOTION_BLUR_TILE_SIZE = 16;
} // namespace

void MotionBlurPass::Run(PassResources& res, const Inputs& in, RenderPassOutputs&)
{
    // モーションブラー (動きのぼかし) パスの本体。
    // 画面にどう効くか: カメラや物体が速く動いたとき、動いた向きに画像が流れるようにぼやけて、動きがなめらかで速く見える。
    // 読むもの: HDR カラー (t5)、深度 (t7)、モーションベクター (t26。画素ごとの移動量)、カメラ関連の定数。
    // 書くもの: motionBlurResult (UAV u5)。あとの合成処理がこれを読む。
    // 呼ばれる時期: HDR の描画が終わったあと、トーンマップ (明るさを画面向けに整える処理) より前。
    // UAV は GPU から書き込めるテクスチャ、SRV は読み取り専用のテクスチャ。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、view: ビュー専用の結果テクスチャ。
    // 設定の有効・無効は、このパスをグラフへ載せるかどうかで決まる (登録する側が見る)。
    auto& r       = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    const auto& view = in.view;

    // シェーダー・結果の書き込み先が無いときは何もしない。
    if (!post.motionBlurShader.IsValid() || !res.Texture(resname::MOTION_BLUR_RESULT).IsValid()) {
        return;
    }

    // 1 グループが 16×16 画素のタイルを受け持つ。グループ内でタイルの周りの速度を見回して支配的な速度を求め、
    // 各画素はその向きに motionBlurSamples 点を並べ、深度で手前と奥を比べて UAV_MOTION_BLUR(u5) に書く。
    // 速度の無い画素は深度バッファ(t7)からワールド位置を復元し、前フレームの ViewProjection 行列で再投影する。
    // @see https://casual-effects.com/research/McGuire2012Blur/index.html
    //      McGuire et al., "A Reconstruction Filter for Plausible Motion Blur", I3D 2012
    // Compute Shader 呼び出しの設定。b は定数バッファ、t は読み取りテクスチャ、u は書き込みテクスチャの番号 (スロット)。
    renderer::ComputeCall mbDC;
    mbDC.shader             = post.motionBlurShader;
    // b0: CameraConstants (invViewProjection)
    mbDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    // b8: motionBlurStrength, motionBlurSamples, prevViewProjection
    mbDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    // t5: 現フレーム HDR カラー
    mbDC.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(res.Target(resname::HDR), 0);
    // t7: シーン深度からワールド位置を復元して再投影する。Terrain を含む完全な
    // 不透明深度（hdrRT）を読む。GBuffer depth には地形が無く、地形ピクセルの速度が誤って
    // 算出されてモーションブラーが破綻するため、Deferred でも hdrRT を使う。
    mbDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(res.Target(resname::HDR));
    // t26: モーションベクター。VelocityPass が動かなかったフレームは無効ハンドルのままで、
    // シェーダーは B=0 を読んで深度再投影へフォールバックする。
    if (res.Blackboard(bbkey::VELOCITY_WRITTEN) && res.Target(resname::VELOCITY).IsValid()) {
        mbDC.srvInputs[srv::VELOCITY]  = resources.RenderTargets().GetColorTexture(res.Target(resname::VELOCITY), 0);
    }
    // u5: UAV_MOTION_BLUR
    // 結果の書き込み先。dispatch の数は、画面全体を 16x16 のタイルで覆う切り上げ割り算 (n + 15) / 16 で求める。
    mbDC.uavOutputs[uav::MOTION_BLUR]      = res.Texture(resname::MOTION_BLUR_RESULT);
    mbDC.dispatchX          = (in.layout.width  + MOTION_BLUR_TILE_SIZE - 1) / MOTION_BLUR_TILE_SIZE;
    mbDC.dispatchY          = (in.layout.height + MOTION_BLUR_TILE_SIZE - 1) / MOTION_BLUR_TILE_SIZE;
    mbDC.dispatchZ          = 1;
    // Compute Shader を実行する。
    r.Dispatch(mbDC, resources);
}

void MotionBlurPass::Setup(PassBuilder& builder) const
{
    // レンダーグラフへの申告。結果テクスチャへ書き、HDR は読み書き両方 (ブラーを重ねた結果を戻すため)。
    builder.Write(resname::MOTION_BLUR_RESULT).ReadWrite(resname::HDR).ReadBlackboardIfWritten(bbkey::VELOCITY_WRITTEN);
    // 速度の生成を省くビューでは深度再投影を使う。
    // 速度テクスチャを生成するビューでだけ、それを読むと申告する。
    if (m_readsVelocity) {
        builder.Read(resname::VELOCITY, PassBuilder::Purpose::COLOR_READ);
    }
}

FBZZ_DEFINE_PASS_WITH(MotionBlurPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
