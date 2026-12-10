/// @file    GTAOPass.cpp
/// @brief   Ground Truth Ambient Occlusion (Horizon-Based AO) パス。
/// @author  Hasegawa Jin
/// @date    2026-06-23

/// @note SSAO より高品質で接触部・コーナー部の陰が自然に締まる。SSAO は半球上のランダム
/// @note サンプルで AO を近似するため法線方向と無関係なアーティファクトが出やすいのに対し、
/// @note GTAO はスライスごとに水平線角度を積分するため物理的に正確な AO が得られる。
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {

void ExecuteGTAOPass(const RenderViewInputs& ctx)
{
    // GTAO (Ground Truth Ambient Occlusion) パスの本体。SSAO と同じく、周囲の光が届きにくい場所を暗くする。
    // 画面にどう効くか: 物の接地部や角の陰が、SSAO より自然に締まって見える。
    // 読むもの: GBuffer の法線 (GBUFFER1) と深度、カメラ・拡張グラフィックスの定数。
    // 書くもの: まず粗い AO (gtaoRaw)、次にぼかした最終結果 (GTAO_RESULT)。
    // 呼ばれる時期: GBuffer が出来たあと、ライティングより前。
    // 2 回の Compute Shader (GPU で画面を並列計算するプログラム) で、(1) 水平線角度の積分による AO 計算、(2) 深度を考慮したぼかし、を行う。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、h: 共有ハンドル表、gtao: GTAO の設定。
    auto& r         = ctx.commands;
    auto& resources = ctx.resources;
    auto& h         = ctx.handles;
    const auto& gtao = ctx.settings.gtao;

    // 設定で無効、シェーダーや作業用・結果用テクスチャ、GBuffer が無いときは何もしない。
    if (!gtao.enabled ||
        !h.gtaoShader.IsValid()     || !h.gtaoBlurShader.IsValid() ||
        !h.gtaoRaw.IsValid()        || !ctx.Res().Texture(resname::GTAO_RESULT).IsValid()       ||
        !ctx.Res().Target(resname::GBUFFER).IsValid()) {
        return;
    }

    // 入出力がこのパスに閉じているので、非同期コンピュートキューへ出せる。
    // 使えなければ false が返り、そのまま描画キューで記録される (絵は変わらない)。
    /// @see Docs/design/async-compute.md
    // 非同期コンピュート (描画と並行して動く計算専用の GPU キュー) を試す。使えなければ描画キューでそのまま実行する。
    const bool async = ctx.settings.geometry.asyncCompute && r.BeginAsyncCompute(resources);

    // GTAO は b8 のパラメータに加え、b5 の texelSize/screenSize でホライゾンの UV
    // オフセットを、time でスライス位相のディザを決める。b5 を更新するパスはこれより
    // 後 (SSAO/DeferredLighting/Composite) にしかなく、束縛だけして更新しないと前
    // フレームの残りを読み初回フレームは UV オフセットが消えて AO が真っ白になるため、
    // 自前で入れて他パスに依存しない。
    // 定数を作って postprocCB (CPU から GPU へ値を渡す定数バッファ) に書き込む。MakeScreenPostProcCB は画面サイズから 1 画素の大きさなどを埋める。
    PostProcCB gtaoData = MakeScreenPostProcCB(ctx.width, ctx.height);
    // 時間を渡すのは、シェーダーがフレームごとにサンプルの向きをずらして (ディザ)、ノイズを時間方向に散らすため。
    gtaoData.time = ctx.time;
    resources.Update(h.postprocCB, &gtaoData, sizeof(PostProcCB));

    // GTAO RAW パス
    // GBuffer1 (法線) と深度から Horizon-Based AO を計算し、UAV_GTAO_RAW (u6) に出力する。
    // 1 回目: AO の計算。法線と深度から Horizon-Based AO (周囲の「水平線」の高さをもとに遮蔽を求める方法) を計算する。
    renderer::ComputeCall gtaoDC;
    gtaoDC.shader            = h.gtaoShader;
    // b0: CameraConstants
    gtaoDC.constantBuffers[cb::CAMERA] = h.frameCB;
    // b5: PostProcConstants (texelSize, screenSize)
    gtaoDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b8: AdvancedGraphicsConstants
    gtaoDC.constantBuffers[cb::ADVANCED_GRAPHICS] = h.advancedGraphicsCB;
    // t6: GBuffer1 (normal)
    gtaoDC.srvInputs[srv::GBUFFER1]      = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 1);
    // t7: Depth
    gtaoDC.srvInputs[srv::DEPTH]      = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    // u6: UAV_GTAO_RAW
    gtaoDC.uavOutputs[uav::GTAO_RAW]     = h.gtaoRaw;
    // 結果は縦横半分の解像度。1 グループは 8x8 スレッドで、(n + 7) / 8 は切り上げ割り算。
    gtaoDC.dispatchX         = (ctx.width  / 2 + 7) / 8;
    gtaoDC.dispatchY         = (ctx.height / 2 + 7) / 8;
    gtaoDC.dispatchZ         = 1;
    // AO の計算を GPU に実行させる。
    r.Dispatch(gtaoDC, resources);

    // GTAO Blur パス
    // 奥行きで重みを付けた 5×5 のぼかしでノイズを除去し、UAV_GTAO_BLUR (u7) に出力する。
    // 2 回目: ぼかし。raw を読んで、結果テクスチャ (GTAO_RESULT) へ書く。
    renderer::ComputeCall blurDC;
    blurDC.shader            = h.gtaoBlurShader;
    // b5: texelSize
    blurDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b0 + t7: 奥行きの差で重みを落とし、輪郭の向こうへ AO がにじまないようにする。
    blurDC.constantBuffers[cb::CAMERA] = h.frameCB;
    blurDC.srvInputs[srv::DEPTH]      = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    // t23: TEX_GTAO (raw)
    blurDC.srvInputs[srv::GTAO]     = h.gtaoRaw;
    // u7: UAV_GTAO_BLUR
    blurDC.uavOutputs[uav::GTAO_BLUR]     = ctx.Res().Texture(resname::GTAO_RESULT);
    blurDC.dispatchX         = (ctx.width  / 2 + 7) / 8;
    blurDC.dispatchY         = (ctx.height / 2 + 7) / 8;
    blurDC.dispatchZ         = 1;
    // ぼかしを GPU に実行させる。
    r.Dispatch(blurDC, resources);

    // 非同期コンピュートの区間を終える。
    if (async) {
        r.EndAsyncCompute();
    }
}


std::string_view GTAOPass::Name() const
{
    // レンダーグラフや診断で使うパスの名前。
    return "GTAO";
}

void GTAOPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // レンダーグラフへの申告: GBuffer を読み、GTAO_RESULT へ書く。
    // HDR は申告しない。GBuffer の法線と深度だけから作るので、本描画前の
    // HDR へ依存を張ると偽の順序制約になる。
    builder.Read(resname::GBUFFER).Write(resname::GTAO_RESULT);
}

bool GTAOPass::IsEnabled(const RenderViewInputs& ctx) const
{
    // 設定で GTAO が有効なときだけ実行する。
    return ctx.settings.IsGtaoActive();
}

void GTAOPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。
    ExecuteGTAOPass(ctx);
}

} // namespace fbzz::renderer
