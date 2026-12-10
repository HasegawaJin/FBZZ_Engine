/// @file    SSAOPass.cpp
/// @brief   Deferred GBuffer を入力に Screen Space Ambient Occlusion を生成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {

void ExecuteSSAOPass(const RenderViewInputs& ctx)
{
    // SSAO (スクリーンスペース・アンビエントオクルージョン) パスの本体。
    // 画面にどう効くか: 壁と床の境目や物の隙間など、周囲の光が届きにくい場所を暗くして、立体感と接地感を出す。
    // 読むもの: GBuffer の法線 (GBUFFER1) と深度、カメラと設定の定数バッファ。
    // 書くもの: まず粗い AO (ssaoRaw)、次にぼかして整えた最終結果 (SSAO テクスチャ)。DeferredLighting がこの 1 枚を読む。
    // 呼ばれる時期: GBuffer (法線・深度などを画面に書いた中間画像) が出来たあと、ライティングより前。
    // 2 回の Compute Shader (GPU で画面を並列計算するプログラム) で、(1) AO 計算、(2) ノイズ除去のぼかし、を行う。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、h: 共有ハンドル表、ao: AO の設定。
    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto& ao = ctx.settings.postProcess.ambientOcclusion;

    // 設定で無効、シェーダーや作業用・結果用テクスチャが無いときは何もしない。
    if (!ao.enabled ||
        !h.ssaoShader.IsValid() || !h.ssaoBlurShader.IsValid() ||
        !h.ssaoRaw.IsValid() || !ctx.Res().Texture(resname::SSAO).IsValid()) {
        return;
    }

    // 入出力がこのパスに閉じているので、非同期コンピュートキューへ出せる。
    // 使えなければ false が返り、そのまま描画キューで記録される (絵は変わらない)。
    /// @see Docs/design/async-compute.md
    // 非同期コンピュート (描画と並行して動く計算専用の GPU キューを使うこと) を試す。
    // 描画の GPU 待ち時間を埋めて全体を速くするための仕組みで、使えなければ普通に描画キューで実行する。
    const bool async = ctx.settings.geometry.asyncCompute && r.BeginAsyncCompute(resources);

    // DeferredLighting が読むのは AO テクスチャ 1 枚。責務を PBR 合成に集中させ、
    // Compute の UAV/SRV 競合もこのパス内に閉じるため。
    // シェーダーへ渡す定数を作る。texelSize は 1 画素ぶんの UV の大きさ、screenSize は画面の画素数、ssaoIntensity は AO の強さ。
    // 作った値は postprocCB (定数バッファ。CPU から GPU へ小さな値を渡す領域) へ書き込む。
    PostProcCB postData{};
    postData.texelSize[0] = 1.0f / static_cast<float>(ctx.width);
    postData.texelSize[1] = 1.0f / static_cast<float>(ctx.height);
    postData.screenSize[0] = static_cast<float>(ctx.width);
    postData.screenSize[1] = static_cast<float>(ctx.height);
    postData.ssaoIntensity = ao.intensity;
    resources.Update(h.postprocCB, &postData, sizeof(PostProcCB));

    // 1 回目: AO の計算。法線 (SRV GBUFFER1) と深度 (SRV DEPTH) を読み、粗い AO を ssaoRaw (UAV) に書く。
    renderer::ComputeCall ssaoDC;
    ssaoDC.shader = h.ssaoShader;
    ssaoDC.constantBuffers[cb::CAMERA] = h.frameCB;
    ssaoDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    ssaoDC.srvInputs[srv::GBUFFER1] = resources.RenderTargets().GetColorTexture(ctx.Res().Target(resname::GBUFFER), 1);
    ssaoDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    ssaoDC.uavOutputs[uav::OUTPUT] = h.ssaoRaw;
    // 結果は縦横半分の解像度で作るので、グループ数は画面の半分の大きさから求める。1 グループは 8x8 スレッドで、(n + 7) / 8 は切り上げ割り算。
    ssaoDC.dispatchX = (ctx.width / 2 + 7) / 8;
    ssaoDC.dispatchY = (ctx.height / 2 + 7) / 8;
    ssaoDC.dispatchZ = 1;
    // AO の計算を GPU に実行させる。
    r.Dispatch(ssaoDC, resources);

    // 2 回目: ぼかし。粗い AO (ssaoRaw) を読み、ノイズを均して最終の SSAO テクスチャへ書く。
    renderer::ComputeCall blurDC;
    blurDC.shader = h.ssaoBlurShader;
    blurDC.constantBuffers[cb::POSTPROC] = h.postprocCB;
    // b0 + t7: 奥行きの差で重みを落とし、輪郭の向こうへ AO がにじまないようにする。
    blurDC.constantBuffers[cb::CAMERA] = h.frameCB;
    blurDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(resname::GBUFFER));
    blurDC.srvInputs[srv::SSAO] = h.ssaoRaw;
    blurDC.uavOutputs[uav::OUTPUT] = ctx.Res().Texture(resname::SSAO);
    blurDC.dispatchX = (ctx.width / 2 + 7) / 8;
    blurDC.dispatchY = (ctx.height / 2 + 7) / 8;
    blurDC.dispatchZ = 1;
    // ぼかしを GPU に実行させる。
    r.Dispatch(blurDC, resources);

    // 非同期コンピュートを始めていたなら、ここで区間を終える。
    if (async) {
        r.EndAsyncCompute();
    }
}


std::string_view SSAOPass::Name() const
{
    // レンダーグラフ (パスの読み書きから実行順を決める仕組み) や診断で使うパスの名前。
    return "SSAO";
}

void SSAOPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // レンダーグラフへの申告: GBuffer を読み、SSAO テクスチャへ書く。
    builder.Read(resname::GBUFFER).Write(resname::SSAO);
}

bool SSAOPass::IsEnabled(const RenderViewInputs& ctx) const
{
    // このパスを実行するかの判定。
    // 設定だけでなくシェーダーと作業バッファの有無まで含んだ判定。
    // 組み立てた RenderSystem 側が ctx へ載せているので、ここでは引くだけ。
    return ctx.ssaoEnabled;
}

void SSAOPass::Execute(PassResources&, const RenderViewInputs& ctx, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。
    ExecuteSSAOPass(ctx);
}

} // namespace fbzz::renderer
