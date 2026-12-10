/// @file    UpscalePass.cpp
/// @brief   内部描画解像度の最終 LDR 画を出力先の実寸へ解像するパス。
/// @author  Hasegawa Jin
/// @date    2026-09-10
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

namespace {

/// @brief 拡大・縮小の別に応じたシェーダーを選ぶ。Run と PSO の要求が同じ選択を使う。
ResourceHandle<ShaderTag> SelectUpscaleShader(const UpscalePass::Inputs& in)
{
    // 内部解像度 (描く大きさ) と出力解像度 (画面の大きさ) の関係から、使うシェーダーを決める。
    // 内部の方が小さければ拡大、大きければ縮小になる。
    // post: ポストプロセスの資源 (拡縮シェーダー)。common: 共有資源 (ただのコピーのシェーダー)。
    const auto& post = in.postProcessResources;
    const auto& layout = in.layout;
    // 拡大は Catmull-Rom、縮小 (renderScale > 1 のスーパーサンプリング) は足跡の箱型平均。
    // Catmull-Rom の負の重みは縮小側だとシャープ化になり、落としたエイリアスを縁に呼び戻すため。
    // 双線形 1 タップの縮小は倍率が 2 を超えると入力を読み飛ばすので、平均する専用シェーダーを使う。
    const bool magnify = layout.width < layout.outputWidth || layout.height < layout.outputHeight;
    // 既定はただのコピー。専用シェーダーが使えるときだけ置き換える。
    auto shader = in.common.copyColorShader;
    if (magnify && post.upscaleShader.IsValid()) {
        shader = post.upscaleShader;
    }
    else if (!magnify && post.downscaleShader.IsValid()) {
        shader = post.downscaleShader;
    }
    return shader;
}

} // namespace

void UpscalePass::Run(PassResources&, const Inputs& in, RenderPassOutputs&)
{
    // アップスケール (解像度の変換) パスの本体。内部解像度で描いた絵を、画面の解像度へ拡大 (または縮小) して出力ターゲットへ写す。
    // 画面にどう効くか: 描画の負荷を下げるため小さく描いた絵を、画面いっぱいに引き伸ばす。拡大時は Catmull-Rom で輪郭をなるべく保つ。
    // 読むもの: チェーン出力 (ここまでのポストプロセス結果) のカラー。書くもの: outputRT (最終出力)。
    // 呼ばれる時期: ポストプロセスの最後。
    auto& resources = in.core.Resources();
    const auto outputRT = in.core.OutputRT();
    const auto chainOutputRT = in.layout.chainOutputRT;

    // 入力が無い、または入力と出力が同じ (解像度変換が要らない) ときは何もしない。
    if (!chainOutputRT.IsValid() || chainOutputRT == outputRT) {
        return;
    }

    // 入力テクスチャを取り出す。
    const auto src = resources.RenderTargets().GetColorTexture(chainOutputRT, 0);
    if (!src.IsValid()) {
        return;
    }

    // 拡大・縮小に合うシェーダーを選ぶ。
    const auto shader = SelectUpscaleShader(in);
    if (!shader.IsValid()) {
        return;
    }

    // 描画先を最終出力に切り替える。
    in.core.Commands().SetRenderTarget(outputRT, resources);

    // b5 に入れるのは «入力» の寸法。Upscale.hlsl はこれでテクセル格子を組む。
    // 入力の画面サイズから 1 テクセルの大きさなどを計算し、定数バッファへ書く。
    const PostProcCB upscaleData = MakeScreenPostProcCB(in.layout.width, in.layout.height);
    resources.Update(in.postProcessResources.postprocCB, &upscaleData, sizeof(PostProcCB));

    // 全画面三角形 (頂点 3 つ) を描く。ピクセルシェーダーが入力テクスチャを拡縮して読み、出力の全画素を埋める。
    renderer::DrawCall dc;
    dc.shader             = shader;
    dc.pipelineState      = in.common.postprocPSO;
    dc.vertexCount        = 3;
    dc.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;
    dc.textures[srv::POST_COLOR]        = src;
    in.core.Commands().Submit(dc, resources);
}

void UpscalePass::Setup(PassBuilder& builder) const
{
    // レンダーグラフへの申告: 拡大元を読み、出力へ書く。
    builder.Read(resname::UPSCALE_SRC).Write(resname::OUTPUT);
}

FBZZ_DEFINE_PASS_WITH(UpscalePass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
