/// @file    GTAOPass.cpp
/// @brief   Ground Truth Ambient Occlusion (Horizon-Based AO) パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note SSAO より高品質で接触部・コーナー部の陰が自然に締まる。SSAO は半球上のランダム
/// @note サンプルで AO を近似するため法線方向と無関係なアーティファクトが出やすいのに対し、
/// @note GTAO はスライスごとに水平線角度を積分するため物理的に正確な AO が得られる。
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {

void GTAOPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // GTAO (Ground Truth Ambient Occlusion) パスの本体。SSAO と同じく、周囲の光が届きにくい場所を暗くする。
    // 画面にどう効くか: 物の接地部や角の陰が、SSAO より自然に締まって見える。
    // 読むもの: GBuffer の法線 (GBUFFER1) と深度、カメラ・拡張グラフィックスの定数。
    // 書くもの: まず粗い AO (gtaoRaw)、次にぼかした最終結果 (GTAO_RESULT)。
    // 呼ばれる時期: GBuffer が出来たあと、ライティングより前。
    // 2 回の Compute Shader (GPU で画面を並列計算するプログラム) で、(1) 水平線角度の積分による AO 計算、(2) 深度を考慮したぼかし、を行う。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、res: 申告した資源の窓口、post: GTAO のシェーダーと定数バッファ、view: ビュー専用の作業テクスチャ、gtao: GTAO の設定。
    auto& r         = in.core.Commands();
    auto& resources = in.core.Resources();
    PassResources res = in.core.Res();
    const auto& post = in.postProcessResources;
    const auto& view = in.view;
    const auto& gtao = in.gtao;
    const uint32_t width = in.layout.width;
    const uint32_t height = in.layout.height;

    // 設定で無効、シェーダーや作業用・結果用テクスチャ、GBuffer が無いときは何もしない。
    if (!gtao.enabled ||
        !post.gtaoShader.IsValid()     || !post.gtaoBlurShader.IsValid() ||
        !res.Texture(resname::GTAO_RAW).IsValid() || !res.Texture(resname::GTAO_RESULT).IsValid() ||
        !res.Target(resname::GBUFFER).IsValid()) {
        return;
    }

    // 入出力がこのパスに閉じているので、非同期コンピュートキューへ出せる。
    // 使えなければ false が返り、そのまま描画キューで記録される (絵は変わらない)。
    /// @see Docs/design/async-compute.md
    // 非同期コンピュート (描画と並行して動く計算専用の GPU キュー) を試す。使えなければ描画キューでそのまま実行する。
    const bool async = in.geometry.asyncCompute && r.BeginAsyncCompute(resources);

    // GTAO は b8 のパラメータに加え、b5 の texelSize/screenSize でホライゾンの UV
    // オフセットを、time でスライス位相のディザを決める。b5 を更新するパスはこれより
    // 後 (SSAO/DeferredLighting/Composite) にしかなく、束縛だけして更新しないと前
    // フレームの残りを読み初回フレームは UV オフセットが消えて AO が真っ白になるため、
    // 自前で入れて他パスに依存しない。
    // 定数を作って postprocCB (CPU から GPU へ値を渡す定数バッファ) に書き込む。MakeScreenPostProcCB は画面サイズから 1 画素の大きさなどを埋める。
    PostProcCB gtaoData = MakeScreenPostProcCB(width, height);
    // 時間を渡すのは、シェーダーがフレームごとにサンプルの向きをずらして (ディザ)、ノイズを時間方向に散らすため。
    gtaoData.time = in.passInputs.time;
    resources.Update(post.postprocCB, &gtaoData, sizeof(PostProcCB));

    // GTAO RAW パス
    // GBuffer1 (法線) と深度から Horizon-Based AO を計算し、UAV_GTAO_RAW (u6) に出力する。
    // 1 回目: AO の計算。法線と深度から Horizon-Based AO (周囲の「水平線」の高さをもとに遮蔽を求める方法) を計算する。
    renderer::ComputeCall gtaoDC;
    gtaoDC.shader            = post.gtaoShader;
    // b0: CameraConstants
    gtaoDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    // b5: PostProcConstants (texelSize, screenSize)
    gtaoDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    // b8: AdvancedGraphicsConstants
    gtaoDC.constantBuffers[cb::ADVANCED_GRAPHICS] = view.advancedGraphicsCB;
    // t6: GBuffer1 (normal)
    gtaoDC.srvInputs[srv::GBUFFER1]      = resources.RenderTargets().GetColorTexture(res.Target(resname::GBUFFER), 1);
    // t7: Depth
    gtaoDC.srvInputs[srv::DEPTH]      = resources.RenderTargets().GetDepthTexture(res.Target(resname::GBUFFER));
    // u6: UAV_GTAO_RAW
    gtaoDC.uavOutputs[uav::GTAO_RAW]     = res.Texture(resname::GTAO_RAW);
    // 結果は縦横半分の解像度。1 グループは 8x8 スレッドで、(n + 7) / 8 は切り上げ割り算。
    gtaoDC.dispatchX         = (width  / 2 + 7) / 8;
    gtaoDC.dispatchY         = (height / 2 + 7) / 8;
    gtaoDC.dispatchZ         = 1;
    // AO の計算を GPU に実行させる。
    r.Dispatch(gtaoDC, resources);

    // GTAO Blur パス
    // 奥行きで重みを付けた 5×5 のぼかしでノイズを除去し、UAV_GTAO_BLUR (u7) に出力する。
    // 2 回目: ぼかし。raw を読んで、結果テクスチャ (GTAO_RESULT) へ書く。
    renderer::ComputeCall blurDC;
    blurDC.shader            = post.gtaoBlurShader;
    // b5: texelSize
    blurDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    // b0 + t7: 奥行きの差で重みを落とし、輪郭の向こうへ AO がにじまないようにする。
    blurDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    blurDC.srvInputs[srv::DEPTH]      = resources.RenderTargets().GetDepthTexture(res.Target(resname::GBUFFER));
    // t23: TEX_GTAO (raw)
    blurDC.srvInputs[srv::GTAO]     = res.Texture(resname::GTAO_RAW);
    // u7: UAV_GTAO_BLUR
    blurDC.uavOutputs[uav::GTAO_BLUR]     = res.Texture(resname::GTAO_RESULT);
    blurDC.dispatchX         = (width  / 2 + 7) / 8;
    blurDC.dispatchY         = (height / 2 + 7) / 8;
    blurDC.dispatchZ         = 1;
    // ぼかしを GPU に実行させる。
    r.Dispatch(blurDC, resources);

    // 非同期コンピュートの区間を終える。
    if (async) {
        r.EndAsyncCompute();
    }
}


void GTAOPass::Setup(PassBuilder& builder, const Plan&) const
{
    // レンダーグラフへの申告: GBuffer を読み、GTAO_RESULT へ書く。
    // HDR は申告しない。GBuffer の法線と深度だけから作るので、本描画前の
    // HDR へ依存を張ると偽の順序制約になる。
    // GTAO_RAW (ぼかし前) と GTAO_RESULT は一時資源で、このパスの間だけ生きる。
    builder.Read(resname::GBUFFER).Write(resname::GTAO_RAW).Write(resname::GTAO_RESULT);
}

bool GTAOPass::IsEnabled(const Plan& plan) const
{
    // 設定で GTAO を使うとき (GTAO が有効で、SSAO が無効) だけ実行する。判定はビューを組む側が aoProvider へ載せている。
    return plan.screenSpace.aoProvider == AoProvider::GTAO;
}

FBZZ_DEFINE_PASS_WITH(GTAOPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
