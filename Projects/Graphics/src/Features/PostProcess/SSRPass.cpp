/// @file    SSRPass.cpp
/// @brief   Screen Space Reflections パス — Compute Shader でレイマーチして映り込みを生成する。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note SSR が使えるのは現在のカメラで見える表面だけ。欠落と交差の不確かさは別 provider へ委ねる。
/// @note GBuffer の法線・深度・金属度が要るため GBuffer 経路でのみ有効。
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/ScreenSpaceBlackboardKeys.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
#include <Graphics/Frame/Passes/RenderPassWith.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../../RHI/Commands/QueuedComputeComposite.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>
#include <Graphics/Features/Geometry/Surfaces/WaterOpticsReads.hpp>
#include <memory>

namespace fbzz::renderer {

FBZZ_DEFINE_PASS_WITH(SSRPass, FBZZ_GRAPHICS_API);
FBZZ_DEFINE_PASS_WITH(SSRResolvePass, FBZZ_GRAPHICS_API);

namespace {
/// @brief SSR の結果を HDR へ加算する全画面三角形 (頂点 3 つ) の描画命令を組み立てて返す。
/// @param[in] post 合成のシェーダーを持つポストプロセスの資源。
/// @param[in] common 全画面描画のパイプライン状態を持つ共通資源。
/// @param[in] view 拡張グラフィックス定数バッファを持つビューの資源。
/// @param[in] ssrResult SSR の結果テクスチャ (グラフの一時資源。論理名 SSR_RESULT から引いたもの)。
/// @return ピクセルシェーダーが SSR の結果 (ssrResult) を HDR に重ねる描画命令。
DrawCall CompositeDraw(const PostProcessResources& post, const CommonRenderResources& common, const RenderViewResources& view,
    ResourceHandle<TextureTag> ssrResult)
{
    DrawCall draw;
    draw.shader = post.ssrResolveShader;
    draw.pipelineState = common.causticsPSO;
    draw.vertexCount = 3;
    draw.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    draw.textures[srv::SSR] = ssrResult;
    return draw;
}
}

bool SSRPass::IsEnabled(const Plan& plan) const
{
    // SSR を実行する計画になっているときだけ true。
    return plan.screenSpace.ssrPassPlanned;
}

void SSRPass::Setup(PassBuilder& builder, const Plan& plan) const
{
    // レンダーグラフへの申告。GBuffer を読み、結果テクスチャと HDR を、構成に応じた形 (読み書き両方か、結果は書くだけで HDR は読むだけか) で申告する。
    // 水域の媒質 (水中の光の通り方を表すテクスチャ) は、外部反射を使わず水域があるときだけ読む。
    builder.Read(resname::GBUFFER)
           .WriteBlackboard(bbkey::SSR_DISPATCH_RECORDED)
           .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    if (plan.screenSpace.ssrQueueComposite) {
        builder.ReadWrite(resname::SSR_RESULT).ReadWrite(resname::HDR);
    }
    else {
        builder.Write(resname::SSR_RESULT).Read(resname::HDR);
    }
    if (!plan.screenSpace.externalReflectionResolvePlanned && plan.water.waterMediumPlanned) {
        DeclareWaterMediumRead(builder);
    }
}

ResourceHandle<ShaderTag> SelectSsrShader(const PostProcessResources& post, const ComputeCall& call)
{
    const bool needsMedium = call.srvBuffers[srv::WATER_MEDIUM_TABLE].IsValid()
        || call.srvInputs[srv::LIGHT_PROBE_SH].IsValid() || call.srvInputs[srv::LIGHT_PROBE_SH_OUTER].IsValid();
    return needsMedium && post.ssrMediumShader.IsValid() ? post.ssrMediumShader : post.ssrShader;
}

void SSRPass::Run(PassResources& passResources, const Inputs& in, RenderPassOutputs&)
{
    // SSR (スクリーンスペース・リフレクション。画面に映っているものだけを使った反射) パスの本体。
    // 画面にどう効くか: 床・水たまり・金属などに、周囲の景色が映り込む。画面の外にあるものは映らない。
    // 読むもの: GBuffer (法線・金属度などの材質情報)、深度、光を当て終えた HDR 画像、IBL (環境光の事前計算結果)、ライトプローブ。
    // 書くもの: 映り込みの色 (ssrResult, UAV)。あとで SSRResolvePass が HDR へ加算する (キュー内合成の構成ではこのパスの中で加算まで行う)。
    // 呼ばれる時期: ライティングが終わって HDR が出来たあと。
    // Compute Shader が画素ごとに視線の反射方向へ画面上を進み (レイマーチ)、反射先の色を探す。
    // 結果テクスチャは、グラフの一時資源として論理名から引く。確保されていなければ何もしない。
    auto& view = in.view;
    const auto ssrResult = passResources.Texture(resname::SSR_RESULT);
    if (!ssrResult.IsValid()) {
        return;
    }
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、frameCB: カメラの定数バッファ、ssr: SSR の設定。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    const auto frameCB = in.common.frameCB;
    const auto& ssr = in.ssr;
    // 他のパスと共有する合図 (ブラックボード) を一旦「何もしていない」状態に戻す。実際に記録できたときだけ true にする。
    passResources.Blackboard(bbkey::SSR_DISPATCH_RECORDED) = false;
    passResources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = false;

    // SSR はパイプライン名でなく GBuffer の有無で判定する。Forward 選択時も不透明物は
    // GBuffer 経由になるため、反射の見た目を Deferred と揃えられる。
    // 設定で無効、または必要なシェーダー・バッファ・描画先のどれかが無いときは何もしない。
    if (!ssr.enabled ||
        !resources.Get(post.ssrShader) || !resources.Get(ssrResult)
        || !resources.Get(frameCB) || !resources.Get(view.advancedGraphicsCB) || !resources.Get(post.postprocCB)
        || !resources.Get(passResources.Target(resname::GBUFFER)) || !resources.Get(passResources.Target(resname::HDR))) {
        return;
    }

    // 入力: GBuffer0(t0), HDR バッファ(t5), GBuffer1(t6), GBuffer 深度(t7),
    // Forward 不透明物を含む HDR 深度(t25)。視点座標からの反射レイを View Space で
    // トレースして映り込み色を UAV_SSR(u3) に書く。
    // Compute Shader の呼び出し設定を作る。
    renderer::ComputeCall ssrDC;
    // 外部の反射解決 (別の方式の反射) を使うかどうかを、定数バッファでシェーダーへ伝える。
    PostProcCB reflectionData{};
    reflectionData.reflectionResolveEnabled = in.screenSpace.externalReflectionResolvePlanned ? 1.0f : 0.0f;
    resources.Update(post.postprocCB, &reflectionData, sizeof(reflectionData));
    // 定数バッファ (カメラ・ポストプロセス・拡張グラフィックス) と、読み取りテクスチャ (GBuffer・HDR・深度) を結び付ける。
    ssrDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    ssrDC.constantBuffers[cb::CAMERA] = frameCB;
    ssrDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    ssrDC.srvInputs[srv::SSR_GBUFFER0]       = resources.RenderTargets().GetColorTexture(passResources.Target(resname::GBUFFER), 0);
    // SSR では TEX_GBUFFER0 スロット (t5) を照明済み HDR 色の入力に使う。
    ssrDC.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(passResources.Target(resname::HDR), 0);
    ssrDC.srvInputs[srv::GBUFFER1]       = resources.RenderTargets().GetColorTexture(passResources.Target(resname::GBUFFER), 1);
    ssrDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(passResources.Target(resname::GBUFFER));
    ssrDC.srvInputs[srv::SCENE_DEPTH]      = resources.RenderTargets().GetDepthTexture(passResources.Target(resname::HDR));
    // 外部の反射解決を使う場合は発光の GBuffer が必要。使わない場合は、IBL (環境光を事前に計算したテクスチャ) とライトプローブ (空間に置いた光の情報) も結び付ける。
    // 反射の色を求めるときのシェーダー側の照明に使われる。
    if (in.screenSpace.externalReflectionResolvePlanned) {
        ssrDC.srvInputs[srv::GBUFFER_EMISSION] = resources.RenderTargets().GetColorTexture(passResources.Target(resname::GBUFFER), 2);
        if (!resources.Get(ssrDC.srvInputs[srv::GBUFFER_EMISSION])) {
            return;
        }
    } else {
        const auto& environment = in.environment;
        ssrDC.srvInputs[srv::IBL_IRRADIANCE] = environment.iblIrradiance;
        ssrDC.srvInputs[srv::IBL_PREFILTER] = environment.iblPrefilter;
        ssrDC.srvInputs[srv::IBL_BRDF_LUT] = in.sky.iblBrdfLut;
        ssrDC.srvInputs[srv::LIGHT_PROBE_SH_OUTER] = environment.lightProbeSH[1];
        ssrDC.srvInputs[srv::LIGHT_PROBE_SH] = environment.lightProbeSH[0];
        for (const auto texture : environment.lightProbeVisibility) {
            if (texture.IsValid()) {
                ssrDC.indirectReadTextures.push_back(texture);
            }
        }
        // 水中の環境鏡面を差し引くときも、本描画と同じ媒質と光路を評価する。
        if (IsWaterMediumActive(in.water, in.access) && view.waterMedium.table.IsValid() && view.waterMediumAtlasRT.IsValid()) {
            ssrDC.srvBuffers[srv::WATER_MEDIUM_TABLE] = view.waterMedium.table;
            ssrDC.srvInputs[srv::WATER_MEDIUM_ATLAS] = resources.RenderTargets().GetColorTexture(view.waterMediumAtlasRT, 0);
        }
    }
    // 必須の入力テクスチャのどれかが無効なら、中途半端に実行せずに終了する。
    for (const uint32_t slot : {srv::SSR_GBUFFER0, srv::POST_COLOR, srv::GBUFFER1, srv::DEPTH, srv::SCENE_DEPTH}) {
        if (!resources.Get(ssrDC.srvInputs[slot])) {
            return;
        }
    }
    // 結び付けた資源を見て、要る計算だけを持つシェーダーを選ぶ。
    ssrDC.shader = SelectSsrShader(post, ssrDC);
    // 結果の書き込み先。8x8 スレッドのグループで画面全体を覆う (n + 7) / 8 は切り上げ割り算。
    ssrDC.uavOutputs[uav::SSR]      = ssrResult;
    ssrDC.dispatchX          = (in.layout.width  + 7) / 8;
    ssrDC.dispatchY          = (in.layout.height + 7) / 8;
    ssrDC.dispatchZ          = 1;
    if (in.screenSpace.ssrQueueComposite) {
        if (!resources.Get(post.ssrResolveShader) || !resources.Get(in.common.causticsPSO)) {
            return;
        }
        // 計算と合成をまとめてキューへ送る。計算を記録できなければ合成も行われず、HDR は変わらない。
        if (!view.ssrComposite) {
            view.ssrComposite = std::make_shared<ComputeCompositeReceipt>();
        }
        compute_composite_detail::Submit(r, resources, ssrDC, passResources.Target(resname::HDR),
            CompositeDraw(post, in.common, view, ssrResult), view.ssrComposite);
        // TAA が履歴を照合する合図は、最後に終わった記録の結果で代える。今回の結果を待つと、積んだ全命令の完了までゲームが止まる。
        // 記録に失敗すると次のフレームで合図が変わり、TAA は履歴を 1 回捨てる。失敗が続いても合図は変わらないので、毎フレーム捨てることはない。
        passResources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = view.ssrComposite->recorded.load();
        return;
    }
    // 通常の経路: 計算だけを記録し、成功したかを合図に残す。合成は SSRResolvePass が行う。
    passResources.Blackboard(bbkey::SSR_DISPATCH_RECORDED) = r.TryDispatch(ssrDC, resources);
}

bool SSRResolvePass::IsEnabled(const Plan& plan) const
{
    // キュー内合成を使わず、外部反射も無いときだけ、この独立した合成パスを実行する。
    const auto& screenSpace = plan.screenSpace;
    return screenSpace.ssrPassPlanned && !screenSpace.externalReflectionResolvePlanned && !screenSpace.ssrQueueComposite;
}

void SSRResolvePass::Setup(PassBuilder& builder, const Plan&) const
{
    // 申告: SSR の結果を読み、HDR を読み書きする (反射を足して書き戻すため)。
    builder.Read(resname::SSR_RESULT).ReadWrite(resname::HDR)
           .ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED)
           .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
}

void SSRResolvePass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // SSR の結果を HDR へ加算する。画素ごとの反射色を、すでにある明るさに足して映り込みを重ねる。
    // 合図が「SSR の計算は記録されていない」なら足さない (古い結果を重ねないため)。
    resources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = false;
    const auto& view = in.view;
    auto& gpu = in.core.Resources();
    const auto hdr = resources.Target(resname::HDR);
    const auto ssrResult = resources.Texture(resname::SSR_RESULT);
    if (!resources.Blackboard(bbkey::SSR_DISPATCH_RECORDED)
        || !gpu.Get(ssrResult) || !gpu.Get(view.advancedGraphicsCB)
        || !gpu.Get(in.postProcessResources.ssrResolveShader) || !gpu.Get(in.common.causticsPSO)
        || !gpu.Get(hdr)) {
        return;
    }
    // 描画先を HDR に切り替えて、反射を重ねる全画面描画を送る。
    in.core.Commands().SetRenderTarget(hdr, gpu);
    in.core.Commands().Submit(CompositeDraw(in.postProcessResources, in.common, view, ssrResult), gpu);
    resources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = true;
}

}
