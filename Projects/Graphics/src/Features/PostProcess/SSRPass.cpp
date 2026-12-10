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
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../../RHI/Commands/QueuedComputeComposite.hpp"
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <cstdlib>
#include <Graphics/Features/Geometry/Lighting/SkyResources.hpp>

namespace fbzz::renderer {
namespace {
/// @note Hybrid の反射選択と TAA の履歴は当該フレームの同期記録を必要とする。
bool QueueRasterComposite(const RenderViewInputs& ctx)
{
    // SSR の計算と合成を、描画キューとは別の「キュー内の記録」にまとめて入れてよいかを判定する。
    // 条件が合わないとき (TAA 有効、外部反射の解決あり、パスの上書きありなど) は、通常どおりその場の順序で記録する。
    // 呼ばれる時期: Setup (申告)、Execute、IsEnabled など、SSR の経路を選ぶたびに呼ばれる。
    // 同一バイナリーで同期経路と比較できるよう、起動時の設定で切り替える。
    // 環境変数 FBZZ_RASTER_SSR_FORCE_SYNC=1 のとき、常に同期経路にする。同じバイナリで 2 つの経路を見比べるための切り替えで、起動後に最初の 1 回だけ読む。
    static const bool forceSynchronous = [] {
        const char* value = std::getenv("FBZZ_RASTER_SSR_FORCE_SYNC");
        return value && value[0] == '1' && value[1] == '\0';
    }();
    // bindless (テクスチャを番号で自由に参照できる仕組み) が使え、ほかの反射処理と順序を合わせる必要が無いときだけ true。
    return !forceSynchronous && ctx.info.GetCapabilities().bindless && !ctx.externalReflectionResolvePlanned
        && !ctx.settings.taa.enabled && ctx.settings.graph.passOverrides.empty();
}

DrawCall CompositeDraw(const RenderViewInputs& ctx)
{
    // SSR の結果を HDR へ加算する全画面三角形 (頂点 3 つ) の描画命令を組み立てて返す。
    // 読むもの: SSR の結果テクスチャ (ssrResult)。ピクセルシェーダーがそれを HDR に重ねる。
    DrawCall draw;
    const auto& view = ReadPart<RenderViewResources>(ctx);
    draw.shader = ReadPart<PostProcessResources>(ctx).ssrResolveShader;
    draw.pipelineState = ReadPart<CommonRenderResources>(ctx).causticsPSO;
    draw.vertexCount = 3;
    draw.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    draw.textures[srv::SSR] = view.ssrResult;
    return draw;
}
}

void ExecuteSSRPass(const RenderViewInputs& ctx)
{
    // SSR (スクリーンスペース・リフレクション。画面に映っているものだけを使った反射) パスの本体。
    // 画面にどう効くか: 床・水たまり・金属などに、周囲の景色が映り込む。画面の外にあるものは映らない。
    // 読むもの: GBuffer (法線・金属度などの材質情報)、深度、光を当て終えた HDR 画像、IBL (環境光の事前計算結果)、ライトプローブ。
    // 書くもの: 映り込みの色 (ssrResult, UAV)。あとで SSRResolvePass が HDR へ加算する (キュー内合成の構成ではこのパスの中で加算まで行う)。
    // 呼ばれる時期: ライティングが終わって HDR が出来たあと。
    // Compute Shader が画素ごとに視線の反射方向へ画面上を進み (レイマーチ)、反射先の色を探す。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、view: ビュー専用の結果テクスチャ、frameCB: カメラの定数バッファ、ssr: SSR の設定。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    const auto& post = ReadPart<PostProcessResources>(ctx);
    const auto& view = ReadPart<RenderViewResources>(ctx);
    const auto frameCB = ReadPart<CommonRenderResources>(ctx).frameCB;
    const auto& ssr = ctx.settings.ssr;
    // 他のパスと共有する合図 (ブラックボード) を一旦「何もしていない」状態に戻す。実際に記録できたときだけ true にする。
    ctx.Res().Blackboard(bbkey::SSR_DISPATCH_RECORDED) = false;
    ctx.Res().Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = false;

    // SSR はパイプライン名でなく GBuffer の有無で判定する。Forward 選択時も不透明物は
    // GBuffer 経由になるため、反射の見た目を Deferred と揃えられる。
    // 設定で無効、または必要なシェーダー・バッファ・描画先のどれかが無いときは何もしない。
    if (!ssr.enabled ||
        !resources.Get(post.ssrShader) || !resources.Get(view.ssrResult)
        || !resources.Get(frameCB) || !resources.Get(view.advancedGraphicsCB) || !resources.Get(post.postprocCB)
        || !resources.Get(ctx.Res().Target(resname::GBUFFER)) || !resources.Get(ctx.Res().Target(resname::HDR))) {
        return;
    }

    // 入力: GBuffer0(t0), HDR バッファ(t5), GBuffer1(t6), GBuffer 深度(t7),
    // Forward 不透明物を含む HDR 深度(t25)。視点座標からの反射レイを View Space で
    // トレースして映り込み色を UAV_SSR(u3) に書く。
    // Compute Shader の呼び出し設定を作る。
    renderer::ComputeCall ssrDC;
    ssrDC.shader             = post.ssrShader;
    // 外部の反射解決 (別の方式の反射) を使うかどうかを、定数バッファでシェーダーへ伝える。
    PostProcCB reflectionData{};
    reflectionData.reflectionResolveEnabled = ctx.externalReflectionResolvePlanned ? 1.0f : 0.0f;
    resources.Update(post.postprocCB, &reflectionData, sizeof(reflectionData));
    // 定数バッファ (カメラ・ポストプロセス・拡張グラフィックス) と、読み取りテクスチャ (GBuffer・HDR・深度) を結び付ける。
    ssrDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    ssrDC.constantBuffers[cb::CAMERA] = frameCB;
    ssrDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    ssrDC.srvInputs[srv::SSR_GBUFFER0]       = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 0);
    // SSR では TEX_GBUFFER0 スロット (t5) を照明済み HDR 色の入力に使う。
    ssrDC.srvInputs[srv::POST_COLOR]       = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
    ssrDC.srvInputs[srv::GBUFFER1]       = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 1);
    ssrDC.srvInputs[srv::DEPTH]       = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    ssrDC.srvInputs[srv::SCENE_DEPTH]      = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::HDR));
    // 外部の反射解決を使う場合は発光の GBuffer が必要。使わない場合は、IBL (環境光を事前に計算したテクスチャ) とライトプローブ (空間に置いた光の情報) も結び付ける。
    // 反射の色を求めるときのシェーダー側の照明に使われる。
    if (ctx.externalReflectionResolvePlanned) {
        ssrDC.srvInputs[srv::GBUFFER_EMISSION] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 2);
        if (!resources.Get(ssrDC.srvInputs[srv::GBUFFER_EMISSION])) {
            return;
        }
    } else {
        ssrDC.srvInputs[srv::IBL_IRRADIANCE] = ctx.iblIrradiance;
        ssrDC.srvInputs[srv::IBL_PREFILTER] = ctx.iblPrefilter;
        ssrDC.srvInputs[srv::IBL_BRDF_LUT] = ReadPart<SkyResources>(ctx).iblBrdfLut;
        ssrDC.srvInputs[srv::LIGHT_PROBE_SH_OUTER] = ctx.lightProbeSH[1];
        ssrDC.srvInputs[srv::LIGHT_PROBE_SH] = ctx.lightProbeSH[0];
        for (const auto texture : ctx.lightProbeVisibility) {
            if (texture.IsValid()) {
                ssrDC.indirectReadTextures.push_back(texture);
            }
        }
        // 水中の環境鏡面を差し引くときも、本描画と同じ媒質と光路を評価する。
        if (IsWaterMediumActive(ctx) && view.waterMedium.table.IsValid() && view.waterMediumAtlasRT.IsValid()) {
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
    // 結果の書き込み先。8x8 スレッドのグループで画面全体を覆う (n + 7) / 8 は切り上げ割り算。
    ssrDC.uavOutputs[uav::SSR]      = view.ssrResult;
    ssrDC.dispatchX          = (ctx.width  + 7) / 8;
    ssrDC.dispatchY          = (ctx.height + 7) / 8;
    ssrDC.dispatchZ          = 1;
    if (QueueRasterComposite(ctx)) {
        if (!resources.Get(post.ssrResolveShader) || !resources.Get(ReadPart<CommonRenderResources>(ctx).causticsPSO)) {
            return;
        }
        // キュー内の合成は記録に成功した場合だけ行い、CPU へ成功状態を公開しない。
        // 計算と合成をまとめてキューへ送る。
        compute_composite_detail::Submit(r, resources, ssrDC, ctx.Res().Target(resname::HDR), CompositeDraw(ctx));
        return;
    }
    // 通常の経路: 計算だけを記録し、成功したかを合図に残す。合成は SSRResolvePass が行う。
    ctx.Res().Blackboard(bbkey::SSR_DISPATCH_RECORDED) = r.TryDispatch(ssrDC, resources);
}


std::string_view SSRPass::Name() const
{
    // レンダーグラフや診断で使うパスの名前。
    return "SSR";
}

void SSRPass::Setup(PassBuilder& builder, const RenderViewInputs& ctx) const
{
    // レンダーグラフへの申告。GBuffer を読み、結果テクスチャと HDR を、構成に応じた形 (読み書き両方か、結果は書くだけで HDR は読むだけか) で申告する。
    // 水域の媒質 (水中の光の通り方を表すテクスチャ) は、外部反射を使わず水域があるときだけ読む。
    builder.Read(resname::GBUFFER)
           .WriteBlackboard(bbkey::SSR_DISPATCH_RECORDED)
           .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
    if (QueueRasterComposite(ctx)) {
        builder.ReadWrite(resname::SSR_RESULT).ReadWrite(resname::HDR);
    }
    else {
        builder.Write(resname::SSR_RESULT).Read(resname::HDR);
    }
    if (!ctx.externalReflectionResolvePlanned && ctx.waterMediumPlanned) {
        builder.Read(resname::WATER_MEDIUM_ATLAS).ReadBlackboardIfWritten(bbkey::WATER_MEDIUM_INVALIDATED);
    }
}

bool SSRPass::IsEnabled(const RenderViewInputs& ctx) const
{
    // SSR を実行する計画になっているときだけ true。
    return ctx.ssrPassPlanned;
}

void SSRPass::Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。結果テクスチャがこのパスで想定したものと違うときは何もしない。
    if (resources.Texture(resname::SSR_RESULT) != ReadPart<RenderViewResources>(ctx).ssrResult) {
        return;
    }
    ExecuteSSRPass(ctx);
}

std::string_view SSRResolvePass::Name() const
{
    // レンダーグラフや診断で使うパスの名前。
    return "SSRResolve";
}
void SSRResolvePass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // 申告: SSR の結果を読み、HDR を読み書きする (反射を足して書き戻すため)。
    builder.Read(resname::SSR_RESULT).ReadWrite(resname::HDR)
           .ReadBlackboardIfWritten(bbkey::SSR_DISPATCH_RECORDED)
           .WriteBlackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED);
}
bool SSRResolvePass::IsEnabled(const RenderViewInputs& ctx) const
{
    // キュー内合成を使わず、外部反射も無いときだけ、この独立した合成パスを実行する。
    return ctx.ssrPassPlanned && !ctx.externalReflectionResolvePlanned && !QueueRasterComposite(ctx);
}
void SSRResolvePass::Execute(PassResources& resources, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // SSR の結果を HDR へ加算する。画素ごとの反射色を、すでにある明るさに足して映り込みを重ねる。
    // 合図が「SSR の計算は記録されていない」なら足さない (古い結果を重ねないため)。
    resources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = false;
    const auto& view = ReadPart<RenderViewResources>(ctx);
    const auto hdr = resources.Target(resname::HDR);
    if (!resources.Blackboard(bbkey::SSR_DISPATCH_RECORDED) || resources.Texture(resname::SSR_RESULT) != view.ssrResult
        || !ctx.resources.Get(view.ssrResult) || !ctx.resources.Get(view.advancedGraphicsCB)
        || !ctx.resources.Get(ReadPart<PostProcessResources>(ctx).ssrResolveShader) || !ctx.resources.Get(ReadPart<CommonRenderResources>(ctx).causticsPSO)
        || !ctx.resources.Get(hdr)) {
        return;
    }
    // 描画先を HDR に切り替えて、反射を重ねる全画面描画を送る。
    ctx.commands.SetRenderTarget(hdr, ctx.resources);
    ctx.commands.Submit(CompositeDraw(ctx), ctx.resources);
    resources.Blackboard(bbkey::SSR_CONTRIBUTION_SUBMITTED) = true;
}

}
