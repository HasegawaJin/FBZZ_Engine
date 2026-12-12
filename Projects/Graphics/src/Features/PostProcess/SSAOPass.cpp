/// @file    SSAOPass.cpp
/// @brief   Deferred GBuffer を入力に Screen Space Ambient Occlusion を生成する。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/ComputeCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::renderer {

void SSAOPass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // SSAO (スクリーンスペース・アンビエントオクルージョン) パスの本体。
    // 画面にどう効くか: 壁と床の境目や物の隙間など、周囲の光が届きにくい場所を暗くして、立体感と接地感を出す。
    // 読むもの: GBuffer の法線 (GBUFFER1) と深度、カメラと設定の定数バッファ。
    // 書くもの: まず粗い AO (ssaoRaw)、次にぼかして整えた最終結果 (SSAO テクスチャ)。DeferredLighting がこの 1 枚を読む。
    // 呼ばれる時期: GBuffer (法線・深度などを画面に書いた中間画像) が出来たあと、ライティングより前。
    // 2 回の Compute Shader (GPU で画面を並列計算するプログラム) で、(1) AO 計算、(2) ノイズ除去のぼかし、を行う。
    // 別名。r: GPU 命令の記録先、resources: GPU 資源の管理、res: 申告した資源の窓口、post: AO のシェーダーと定数バッファ、ao: AO の設定。
    auto& r = in.core.Commands();
    auto& resources = in.core.Resources();
    PassResources res = in.core.Res();
    const PostProcessResources& post = in.postProcessResources;
    const auto& ao = in.postProcess.ambientOcclusion;
    const uint32_t width = in.layout.width;
    const uint32_t height = in.layout.height;

    // 設定で無効、シェーダーや作業用・結果用テクスチャが無いときは何もしない。
    if (!ao.enabled ||
        !post.ssaoShader.IsValid() || !post.ssaoBlurShader.IsValid() ||
        !res.Texture(resname::SSAO_RAW).IsValid() || !res.Texture(resname::SSAO).IsValid()) {
        return;
    }

    // 入出力がこのパスに閉じているので、非同期コンピュートキューへ出せる。
    // 使えなければ false が返り、そのまま描画キューで記録される (絵は変わらない)。
    /// @see Docs/design/async-compute.md
    // 非同期コンピュート (描画と並行して動く計算専用の GPU キューを使うこと) を試す。
    // 描画の GPU 待ち時間を埋めて全体を速くするための仕組みで、使えなければ普通に描画キューで実行する。
    const bool async = in.geometry.asyncCompute && r.BeginAsyncCompute(resources);

    // DeferredLighting が読むのは AO テクスチャ 1 枚。責務を PBR 合成に集中させ、
    // Compute の UAV/SRV 競合もこのパス内に閉じるため。
    // シェーダーへ渡す定数を作る。texelSize は 1 画素ぶんの UV の大きさ、screenSize は画面の画素数、ssaoIntensity は AO の強さ。
    // 作った値は postprocCB (定数バッファ。CPU から GPU へ小さな値を渡す領域) へ書き込む。
    PostProcCB postData{};
    postData.texelSize[0] = 1.0f / static_cast<float>(width);
    postData.texelSize[1] = 1.0f / static_cast<float>(height);
    postData.screenSize[0] = static_cast<float>(width);
    postData.screenSize[1] = static_cast<float>(height);
    postData.ssaoIntensity = ao.intensity;
    resources.Update(post.postprocCB, &postData, sizeof(PostProcCB));

    // 1 回目: AO の計算。法線 (SRV GBUFFER1) と深度 (SRV DEPTH) を読み、粗い AO を ssaoRaw (UAV) に書く。
    renderer::ComputeCall ssaoDC;
    ssaoDC.shader = post.ssaoShader;
    ssaoDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    ssaoDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    ssaoDC.srvInputs[srv::GBUFFER1] = resources.RenderTargets().GetColorTexture(res.Target(resname::GBUFFER), 1);
    ssaoDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(res.Target(resname::GBUFFER));
    ssaoDC.uavOutputs[uav::OUTPUT] = res.Texture(resname::SSAO_RAW);
    // 結果は縦横半分の解像度で作るので、グループ数は画面の半分の大きさから求める。1 グループは 8x8 スレッドで、(n + 7) / 8 は切り上げ割り算。
    ssaoDC.dispatchX = (width / 2 + 7) / 8;
    ssaoDC.dispatchY = (height / 2 + 7) / 8;
    ssaoDC.dispatchZ = 1;
    // AO の計算を GPU に実行させる。
    r.Dispatch(ssaoDC, resources);

    // 2 回目: ぼかし。粗い AO (ssaoRaw) を読み、ノイズを均して最終の SSAO テクスチャへ書く。
    renderer::ComputeCall blurDC;
    blurDC.shader = post.ssaoBlurShader;
    blurDC.constantBuffers[cb::POSTPROC] = post.postprocCB;
    // b0 + t7: 奥行きの差で重みを落とし、輪郭の向こうへ AO がにじまないようにする。
    blurDC.constantBuffers[cb::CAMERA] = in.common.frameCB;
    blurDC.srvInputs[srv::DEPTH] = resources.RenderTargets().GetDepthTexture(res.Target(resname::GBUFFER));
    blurDC.srvInputs[srv::SSAO] = res.Texture(resname::SSAO_RAW);
    blurDC.uavOutputs[uav::OUTPUT] = res.Texture(resname::SSAO);
    blurDC.dispatchX = (width / 2 + 7) / 8;
    blurDC.dispatchY = (height / 2 + 7) / 8;
    blurDC.dispatchZ = 1;
    // ぼかしを GPU に実行させる。
    r.Dispatch(blurDC, resources);

    // 非同期コンピュートを始めていたなら、ここで区間を終える。
    if (async) {
        r.EndAsyncCompute();
    }
}


void SSAOPass::Setup(PassBuilder& builder, const Plan&) const
{
    // レンダーグラフへの申告: GBuffer を読み、粗い AO (SSAO_RAW) と最終の SSAO テクスチャへ書く。
    // 2 つとも一時資源で、このパスの間だけ生きる。SSAO_RAW はこのパスの外から読まれない。
    builder.Read(resname::GBUFFER).Write(resname::SSAO_RAW).Write(resname::SSAO);
}

bool SSAOPass::IsEnabled(const Plan& plan) const
{
    // このパスを実行するかの判定。
    // 設定だけでなくシェーダーと作業バッファの有無まで含んだ判定。
    // 組み立てた側 (PrepareScreenSpaceViewEffects) が screenSpace.aoProvider == AoProvider::SSAO へ載せているので、ここでは引くだけ。
    return plan.screenSpace.aoProvider == AoProvider::SSAO;
}

FBZZ_DEFINE_PASS_WITH(SSAOPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
