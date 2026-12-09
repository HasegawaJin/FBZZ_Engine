/// @file    LensFlarePass.cpp
/// @brief   スクリーンスペースレンズフレアを HDR バッファへ加算合成するパス
/// @author  Hasegawa Jin
/// @date    2026-06-23

#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "../Geometry/GeometryPipelineRequests.hpp"
#include <algorithm>

namespace fbzz::renderer {

void ExecuteLensFlarePass(const RenderViewInputs& ctx)
{
    // レンズフレア (強い光源がレンズ内で反射して出る、光の筋や丸いゴースト) を HDR 画像へ足すパスの本体。
    // 画面にどう効くか: 太陽や強い光の周りに、カメラで撮ったような光の反射が加わる。
    // 読むもの: HDR カラー (明るさの上限の無い画像)。書くもの: 作業用の半解像度テクスチャ (bloomHalf) に輝点を取り出し、それを使って HDR へ加算描画する。
    // 呼ばれる時期: Bloom より前 (フレアを Bloom でも光らせるため)。
    // 手順: (1) 明るい点だけを半解像度で取り出す Compute Shader、(2) 取り出した点をもとにフレアを描く全画面描画。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、h: 共有ハンドル表、rs: 全設定、lf: レンズフレアの設定。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& rs  = ctx.settings;
    const auto& lf  = rs.lensFlare;

    // 設定で無効・強さ 0・必要なシェーダー (フレア描画、輝点抽出) や作業用テクスチャが無いときは何もしない。
    if (!lf.enabled || lf.intensity <= 0.0f ||
        !h.lensFlareShader.IsValid() || !h.lensFlarePSO.IsValid() ||
        !h.bloomDownShader.IsValid() ||
        !h.bloomHalf.IsValid()       || !ctx.Res().Target(resname::HDR).IsValid()) {
        return;
    }

    // 光源抽出は Bloom と同じ CS を使い回すので、CB も BloomDownsample の規約で埋める。
    // texelSize は書き込み先 (bloomHalf=半解像度)、bloomSrcTexel は読み込み元
    // (HDR=全解像度)。BloomDownsample は texelSize から直接 UV を作るため、全解像度の
    // 値を渡すと UV が半分になり画面左上 1/4 を引き伸ばしたものが抽出結果になる。
    // 輝点抽出は半解像度で行う (処理する画素数が 1/4 で済む)。0 になって割り算が壊れないよう最小 1 にしている。
    const uint32_t halfW = std::max(1u, ctx.width  / 2);
    const uint32_t halfH = std::max(1u, ctx.height / 2);
    // 抽出用シェーダーに渡す定数を作る。
    PostProcCB flareData = MakeScreenPostProcCB(halfW, halfH);
    // screenSize だけは LensFlare の PS が縦横比に使うので全解像度のまま渡す。
    flareData.screenSize[0] = static_cast<float>(ctx.width);
    flareData.screenSize[1] = static_cast<float>(ctx.height);
    flareData.bloomSrcTexel[0] = 1.0f / static_cast<float>(std::max(1u, ctx.width));
    flareData.bloomSrcTexel[1] = 1.0f / static_cast<float>(std::max(1u, ctx.height));
    flareData.bloomThreshold = rs.postProcess.bloom.threshold;
    flareData.bloomSoftKnee  = rs.postProcess.bloom.softKnee;
    // 輝点の選別が本パスの目的なので、閾値は必ず掛ける。
    flareData.bloomApplyThreshold = 1.0f;
    flareData.bloomAdditive       = 0.0f;
    // BloomDownsample は bloomIntensity <= 0 を「Bloom 無効」と見なして出力をゼロ埋めする。
    flareData.bloomIntensity = 1.0f;
    resources.Update(h.postprocCB, &flareData, sizeof(PostProcCB));

    // 本パスは Bloom より前に走る (フレアを Bloom に乗せるため)。つまり bloomHalf には
    // 今フレームの輝点がまだ無く、Bloom 自体が無効なら一度も書かれない。他パスと共有の
    // バッファに自前で輝度抽出を焼き、後段の Bloom が上書きする前に読み切る。
    // 輝点抽出: HDR (SRV) を読み、閾値より明るい部分だけを bloomHalf (UAV) へ書く Compute Shader を設定する。
    renderer::ComputeCall brightDC;
    brightDC.shader             = h.bloomDownShader;
    brightDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    brightDC.srvInputs[srv::BLOOM]      = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::HDR), 0);
    brightDC.uavOutputs[uav::OUTPUT]      = h.bloomHalf;
    // 半解像度を 8x8 スレッドのグループで覆う数。(n + 7) / 8 は切り上げ割り算。
    brightDC.dispatchX = (std::max(1u, ctx.width  / 2) + 7) / 8;
    brightDC.dispatchY = (std::max(1u, ctx.height / 2) + 7) / 8;
    brightDC.dispatchZ = 1;
    // 輝点抽出を GPU に実行させる。
    r.Dispatch(brightDC, resources);

    // 描画先を HDR 画像へ切り替える。次のフレア描画はここへ重ねて書かれる。
    r.SetRenderTarget(ctx.Res().Target(resname::HDR), resources);

    // フレアの描画: 全画面三角形 (頂点 3 つ) を描き、ピクセルシェーダーが bloomHalf の輝点から光の筋やゴーストを作って HDR へ重ねる。
    renderer::DrawCall flareDC;
    flareDC.shader             = h.lensFlareShader;
    flareDC.pipelineState      = h.lensFlarePSO;
    flareDC.vertexCount        = 3;
    flareDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    flareDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    flareDC.textures[srv::POST_COLOR]        = h.bloomHalf;
    // 描画命令を GPU へ送る。
    r.Submit(flareDC, resources);
}


void LensFlarePass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // レンダーグラフへの申告: HDR は読み書き両方、LENS_FLARE_SOURCE は書き込み。
    builder.ReadWrite(resname::HDR).Write(resname::LENS_FLARE_SOURCE);
}

bool LensFlarePass::IsEnabled(const RenderViewInputs& ctx) const
{
    // 設定でレンズフレアが有効なときだけ実行する。
    return ctx.settings.lensFlare.enabled;
}

void LensFlarePass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& ctx) const
{
    // 描画前に、フレア描画用の PSO (描画設定のまとまり) を要求する。描画先は HDR。
    RequestDrawPipeline(sink, ctx.handles.lensFlareShader, ctx.handles.lensFlarePSO, ctx.resourceRegistry.Target(resname::HDR));
}

void LensFlarePass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。
    ExecuteLensFlarePass(ctx);
}
} // namespace fbzz::renderer
