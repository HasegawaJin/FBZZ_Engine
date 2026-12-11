/// @file    LensFlarePass.cpp
/// @brief   スクリーンスペースレンズフレアを HDR バッファへ加算合成するパス
/// @author  Hasegawa Jin
/// @date    2026-06-23

#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Geometry/GeometryRoute.hpp>
#include <algorithm>

namespace fbzz::renderer {

void LensFlarePass::Run(PassResources& res, const Inputs& in, RenderPassOutputs&)
{
    // レンズフレア (強い光源がレンズ内で反射して出る、光の筋や丸いゴースト) を HDR 画像へ足すパスの本体。
    // 画面にどう効くか: 太陽や強い光の周りに、カメラで撮ったような光の反射が加わる。
    // 読むもの: HDR カラー (明るさの上限の無い画像)。書くもの: 作業用の半解像度テクスチャ (bloomHalf) に輝点を取り出し、それを使って HDR へ加算描画する。
    // 呼ばれる時期: Bloom より前 (フレアを Bloom でも光らせるため)。
    // 手順: (1) 明るい点だけを半解像度で取り出す Compute Shader、(2) 取り出した点をもとにフレアを描く全画面描画。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、post: ポストプロセスの資源、view: ビュー専用の作業テクスチャ、lf: レンズフレアの設定。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    const auto& post = in.postProcessResources;
    const auto& view = in.view;
    const auto& lf  = in.lensFlare;
    const uint32_t width = in.layout.width;
    const uint32_t height = in.layout.height;

    // 設定で無効・強さ 0・必要なシェーダー (フレア描画、輝点抽出) や作業用テクスチャが無いときは何もしない。
    if (!lf.enabled || lf.intensity <= 0.0f ||
        !post.lensFlareShader.IsValid() || !post.lensFlarePSO.IsValid() ||
        !post.bloomDownShader.IsValid() ||
        !res.Texture(resname::LENS_FLARE_SOURCE).IsValid() || !res.Target(resname::HDR).IsValid()) {
        return;
    }

    // 光源抽出は Bloom と同じ CS を使い回すので、CB も BloomDownsample の規約で埋める。
    // texelSize は書き込み先 (bloomHalf=半解像度)、bloomSrcTexel は読み込み元
    // (HDR=全解像度)。BloomDownsample は texelSize から直接 UV を作るため、全解像度の
    // 値を渡すと UV が半分になり画面左上 1/4 を引き伸ばしたものが抽出結果になる。
    // 輝点抽出は半解像度で行う (処理する画素数が 1/4 で済む)。0 になって割り算が壊れないよう最小 1 にしている。
    const uint32_t halfW = std::max(1u, width  / 2);
    const uint32_t halfH = std::max(1u, height / 2);
    // 抽出用シェーダーに渡す定数を作る。
    PostProcCB flareData = MakeScreenPostProcCB(halfW, halfH);
    // screenSize だけは LensFlare の PS が縦横比に使うので全解像度のまま渡す。
    flareData.screenSize[0] = static_cast<float>(width);
    flareData.screenSize[1] = static_cast<float>(height);
    flareData.bloomSrcTexel[0] = 1.0f / static_cast<float>(std::max(1u, width));
    flareData.bloomSrcTexel[1] = 1.0f / static_cast<float>(std::max(1u, height));
    flareData.bloomThreshold = in.postProcess.bloom.threshold;
    flareData.bloomSoftKnee  = in.postProcess.bloom.softKnee;
    // 輝点の選別が本パスの目的なので、閾値は必ず掛ける。
    flareData.bloomApplyThreshold = 1.0f;
    flareData.bloomAdditive       = 0.0f;
    // BloomDownsample は bloomIntensity <= 0 を「Bloom 無効」と見なして出力をゼロ埋めする。
    flareData.bloomIntensity = 1.0f;
    resources.Update(post.postprocCB, &flareData, sizeof(PostProcCB));

    // 本パスは Bloom より前に走る (フレアを Bloom に乗せるため)。つまり Bloom の連鎖にはまだ
    // 今フレームの輝点が無い。そこでこのパス専用の一時資源 (LENS_FLARE_SOURCE) に自前で輝度抽出を焼き、
    // その場で読み切る。Bloom の連鎖とは別の資源だが、寿命が重ならないのでメモリは共有される。
    // 輝点抽出: HDR (SRV) を読み、閾値より明るい部分だけを bloomHalf (UAV) へ書く Compute Shader を設定する。
    renderer::ComputeCall brightDC;
    brightDC.shader             = post.bloomDownShader;
    brightDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    brightDC.srvInputs[srv::BLOOM]      = resources.RenderTargets().GetColorTexture(res.Target(resname::HDR), 0);
    brightDC.uavOutputs[uav::OUTPUT]      = res.Texture(resname::LENS_FLARE_SOURCE);
    // 半解像度を 8x8 スレッドのグループで覆う数。(n + 7) / 8 は切り上げ割り算。
    brightDC.dispatchX = (std::max(1u, width  / 2) + 7) / 8;
    brightDC.dispatchY = (std::max(1u, height / 2) + 7) / 8;
    brightDC.dispatchZ = 1;
    // 輝点抽出を GPU に実行させる。
    r.Dispatch(brightDC, resources);

    // 描画先を HDR 画像へ切り替える。次のフレア描画はここへ重ねて書かれる。
    r.SetRenderTarget(res.Target(resname::HDR), resources);

    // フレアの描画: 全画面三角形 (頂点 3 つ) を描き、ピクセルシェーダーが bloomHalf の輝点から光の筋やゴーストを作って HDR へ重ねる。
    renderer::DrawCall flareDC;
    flareDC.shader             = post.lensFlareShader;
    flareDC.pipelineState      = post.lensFlarePSO;
    flareDC.vertexCount        = 3;
    flareDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    flareDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    flareDC.textures[srv::POST_COLOR]        = res.Texture(resname::LENS_FLARE_SOURCE);
    // 描画命令を GPU へ送る。
    r.Submit(flareDC, resources);
}


void LensFlarePass::Setup(PassBuilder& builder, const Plan&) const
{
    // レンダーグラフへの申告: HDR は読み書き両方、LENS_FLARE_SOURCE は書き込み。
    builder.ReadWrite(resname::HDR).Write(resname::LENS_FLARE_SOURCE);
}

bool LensFlarePass::IsEnabled(const Plan& plan) const
{
    // 設定でレンズフレアが有効なときだけ実行する。
    return plan.lensFlare.enabled;
}

FBZZ_DEFINE_PASS_WITH(LensFlarePass, FBZZ_GRAPHICS_API);
} // namespace fbzz::renderer
