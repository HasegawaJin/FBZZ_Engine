/// @file    ContactShadowsPass.cpp
/// @brief   コンタクトシャドウ — スクリーンスペースのビュー空間レイマーチで。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note シャドウマップが届かない小物直下・近傍の接触影を高精度に生成する Compute パス。
/// @note 通常のシャドウマップはテクセルサイズ/キャスケード遷移の解像度限界で小物に張り付く
/// @note 細かい影を正確に表現できないため、スクリーンスペースで深度バッファを直接トレース
/// @note し解像度に依らない鋭い接触影を低コストで追加する。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {

namespace {

/// @brief 接触影がたどる深度の資源を選ぶ。
/// @param[in] screenSpace ビューを組む側が決めた画面空間の計画。
/// @return Forward の不透明物を先に描いた構成では、それも含む深度。それ以外は GBuffer。
GraphTargetId PlannedDepthSource(const RenderScreenSpaceState& screenSpace)
{
    return screenSpace.forwardOpaqueFirst ? resname::OPAQUE_DEPTH : resname::GBUFFER;
}

} // namespace

void ContactShadowsPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // 接触影 (コンタクトシャドウ) パスの本体。シャドウマップでは出せない、物が地面や壁に触れる付近の細かい影を足す。
    // 画面にどう効くか: 小物の足元や隙間に鋭い影が付き、物が宙に浮いて見えるのを防ぐ。
    // 読むもの: 深度バッファ (各画素のカメラからの距離)、カメラ・ライト・拡張グラフィックスの定数バッファ。
    // 書くもの: 接触影の結果テクスチャ (CONTACT_SHADOW_RESULT)。値は 1 = 照らされている、0 = 遮られている。ライティングが影の係数に掛ける。
    // 呼ばれる時期: 不透明物の深度が確定したあと、ライティングより前。
    // Compute Shader (GPU で画面を格子状のスレッドに分けて並列計算するプログラム) で実行する。
    // 長い名前を短くするための別名。r: GPU 命令の記録先、resources: GPU 資源の管理、res: 申告した資源の窓口、cs: 接触影の設定。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    PassResources res = in.core.Res();
    const auto& cs  = in.contactShadow;
    const PostProcessResources& post = in.postProcessResources;

    // 設定で無効、シェーダーが無い、結果の書き込み先が無い、のいずれかなら何もしない。
    if (!cs.enabled ||
        !post.contactShadowShader.IsValid() || !res.Texture(resname::CONTACT_SHADOW_RESULT).IsValid()) {
        return;
    }

    // 深度を読む元を選ぶ。
    // Forward でもプリパス後は GBuffer に深度がある。描画方式だけで選ぶと未描画の HDR 深度を読む。
    // GBuffer の深度だけをたどると、Forward で描く物が影を落とさない。
    const auto depthTarget = in.screenSpace.gbufferDepthReady
        ? res.Target(PlannedDepthSource(in.screenSpace)) : res.Target(resname::HDR);
    // Compute Shader 呼び出しの設定をまとめる。定数バッファ (b)・読み取りテクスチャ (SRV)・書き込みテクスチャ (UAV) の順に結び付ける。UAV は GPU から書き込めるテクスチャのこと。
    ComputeCall csDC;
    csDC.shader = post.contactShadowShader;
    csDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    csDC.constantBuffers[cb::LIGHT] = in.common.lightCB;
    csDC.constantBuffers[cb::ADVANCED_GRAPHICS] = in.view.advancedGraphicsCB;
    csDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(depthTarget);
    csDC.uavOutputs[uav::CONTACT_SHADOW] = res.Texture(resname::CONTACT_SHADOW_RESULT);
    // 結果テクスチャは縦横半分の解像度 (ContactShadows.cs.hlsl の出力が半解像度) なので、グループ数も画面の縦横を 2 で割って求める。
    // 1 グループは 8x8 スレッドなので、切り上げ割り算 (n + 7) / 8 で全体を覆うグループ数を求める。
    csDC.dispatchX          = (in.layout.width  / 2 + 7) / 8;
    csDC.dispatchY          = (in.layout.height / 2 + 7) / 8;
    csDC.dispatchZ          = 1;
    // 設定した Compute Shader を GPU に実行させる (Dispatch = スレッドグループの数を指定して起動する命令)。
    r.Dispatch(csDC, resources);
}


void ContactShadowsPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // レンダーグラフへ「このパスは何を読み、何を書くか」を申告する。申告をもとに実行順やリソースの寿命が決まる。
    // HDR は申告しない。本体は gbufferDepthReady が false のときだけ HDR の
    // 深度へ落ちるが、このパスが載るのは «GBuffer が揃う» 経路だけ。申告すると
    // 本描画前の HDR へ偽の依存が張られる。
    // 不透明物の深度の面だけを読み、接触影の結果を書く、と申告する。
    builder.Read(PlannedDepthSource(plan.screenSpace), PassBuilder::Purpose::DEPTH_READ).Write(resname::CONTACT_SHADOW_RESULT);
}

bool ContactShadowsPass::IsEnabled(const Plan& plan) const
{
    // 設定の接触影が有効なときだけパスを実行する。
    return plan.contactShadow.enabled;
}

FBZZ_DEFINE_PASS_WITH(ContactShadowsPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
