/// @file    PostProcessOutputPass.cpp
/// @brief   ポストプロセスチェーンの最新画像を最終出力へ描くパス (FXAA・コピー・TAA の書き出し)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

namespace {

void DrawPostProcessOutput(const RenderViewInputs& context, ResourceHandle<RenderTargetTag> output,
    ResourceHandle<ShaderTag> shader)
{
    // ポストプロセス出力 (FXAA またはそのままのコピー) を、全画面三角形で 1 回描く共通処理。
    // 画面にどう効くか: FXAA の場合は輪郭のギザギザ (ジャギー) をぼかして目立たなくする。コピーの場合は画像をそのまま渡す。
    // 読むもの: ブラックボードの FXAA_INPUT テクスチャ (直前までのポストプロセス結果)。書くもの: 引数 output のレンダーターゲット。
    // 呼ばれる時期: ポストプロセスの最終段付近。
    const auto& handles = context.handles;
    const auto input = context.Res().Blackboard(bbkey::FXAA_INPUT);
    // シェーダーか入力テクスチャが無いときは描けないので何もしない。
    if (!shader.IsValid() || !input.IsValid()) {
        return;
    }

    // 描画先 (レンダーターゲット) を出力用に切り替える。以降の描画はここへ書かれる。
    context.commands.SetRenderTarget(output, context.resources);

    // FXAA は内部解像度からサンプル間隔を求める。手前のパスが設定した定数は使い回さない。
    // 画面サイズから、シェーダーが 1 画素ぶんの隣を知るための値 (テクセルの大きさなど) を作り、定数バッファへ書き込む。
    const auto constants = MakeScreenPostProcCB(context.width, context.height);
    context.resources.Update(handles.postprocCB, &constants, sizeof(constants));

    // 全画面三角形は頂点バッファを使わず頂点 3 つだけ指定し、頂点位置はシェーダー内で作る。画面全体を覆う大きな三角形になる。
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3;
    // 描画命令の設定: シェーダー、パイプライン (PSO)、定数バッファ (POSTPROC)、入力テクスチャを結び付けて、まとめて GPU へ送る。
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = handles.postprocPSO;
    draw.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    draw.constantBuffers[cb::POSTPROC] = handles.postprocCB;
    draw.textures[srv::POST_COLOR] = input;
    context.commands.Submit(draw, context.resources);
}

} // namespace

void ExecuteFxaaPass(const RenderViewInputs& context)
{
    // FXAA (高速な近似アンチエイリアス。画像の明暗の差から輪郭を見つけて、そこだけぼかす) を実行する。
    // 設定で FXAA が有効なときだけ、チェーンの出力ターゲットへ描く。
    if (context.settings.postProcess.fxaaEnabled) {
        DrawPostProcessOutput(context, context.chainOutputRT, context.handles.fxaaShader);
    }
}

void ExecuteTAABlitPass(const RenderViewInputs& context)
{
    // TAA (時間をまたいだアンチエイリアス) の結果を、色を変えずにチェーンの出力ターゲットへ写す (blit = コピー描画)。
    // FXAA を使わない場合に、結果を次の段へ渡すために使う。
    DrawPostProcessOutput(context, context.chainOutputRT, context.handles.copyColorShader);
}

void PostProcessOutputPass::Setup(PassBuilder& builder, const RenderViewInputs&) const
{
    // レンダーグラフへの申告: 入力 (m_input) を読み、出力 (m_output) へ書く。
    // 直前までの結果のテクスチャは、ブラックボードの FXAA_INPUT で受け取る。書き手 (合成・TAA・カスタム効果・輪郭) が載らなければ無効ハンドルになる。
    builder.Read(m_input).Write(m_output).ReadBlackboardIfWritten(bbkey::FXAA_INPUT);
}

void PostProcessOutputPass::RequestPipelines(PipelineRequestSink& sink, const RenderViewInputs& context) const
{
    // 描画の前に必要な PSO を要求する。FXAA なら FXAA 用、それ以外ならコピー用のシェーダーを使う。
    const auto shader = m_filter == Filter::FXAA ? context.handles.fxaaShader : context.handles.copyColorShader;
    RequestFullscreenPipeline(sink, context, shader, context.resourceRegistry.Target(m_output));
}

void PostProcessOutputPass::Execute(PassResources& resources, const RenderViewInputs& context, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。Request したものと同じシェーダーの組み合わせで描く。
    const auto shader = m_filter == Filter::FXAA ? context.handles.fxaaShader : context.handles.copyColorShader;
    DrawPostProcessOutput(context, resources.Target(m_output), shader);
}

} // namespace fbzz::renderer
