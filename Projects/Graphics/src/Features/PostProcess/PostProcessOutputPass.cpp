/// @file    PostProcessOutputPass.cpp
/// @brief   ポストプロセスチェーンの最新画像を最終出力へ描くパス (FXAA・コピー・TAA の書き出し)。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Features/PostProcess/PostProcessPasses.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

namespace {

void DrawPostProcessOutput(const PostProcessOutputPass::Inputs& in, PassResources& res,
    ResourceHandle<RenderTargetTag> output, ResourceHandle<ShaderTag> shader)
{
    // ポストプロセス出力 (FXAA またはそのままのコピー) を、全画面三角形で 1 回描く共通処理。
    // 画面にどう効くか: FXAA の場合は輪郭のギザギザ (ジャギー) をぼかして目立たなくする。コピーの場合は画像をそのまま渡す。
    // 読むもの: ブラックボードの FXAA_INPUT テクスチャ (直前までのポストプロセス結果)。書くもの: 引数 output のレンダーターゲット。
    // 呼ばれる時期: ポストプロセスの最終段付近。
    auto& resources = in.core.Resources();
    const auto input = res.Blackboard(bbkey::FXAA_INPUT);
    // シェーダーか入力テクスチャが無いときは描けないので何もしない。
    if (!shader.IsValid() || !input.IsValid()) {
        return;
    }

    // 描画先 (レンダーターゲット) を出力用に切り替える。以降の描画はここへ書かれる。
    in.core.Commands().SetRenderTarget(output, resources);

    // FXAA は内部解像度からサンプル間隔を求める。手前のパスが設定した定数は使い回さない。
    // 画面サイズから、シェーダーが 1 画素ぶんの隣を知るための値 (テクセルの大きさなど) を作り、定数バッファへ書き込む。
    const auto constants = MakeScreenPostProcCB(in.layout.width, in.layout.height);
    resources.Update(in.postProcessResources.postprocCB, &constants, sizeof(constants));

    // 全画面三角形は頂点バッファを使わず頂点 3 つだけ指定し、頂点位置はシェーダー内で作る。画面全体を覆う大きな三角形になる。
    constexpr uint32_t FULLSCREEN_TRIANGLE_VERTICES = 3;
    // 描画命令の設定: シェーダー、パイプライン (PSO)、定数バッファ (POSTPROC)、入力テクスチャを結び付けて、まとめて GPU へ送る。
    DrawCall draw;
    draw.shader = shader;
    draw.pipelineState = in.common.postprocPSO;
    draw.vertexCount = FULLSCREEN_TRIANGLE_VERTICES;
    draw.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;
    draw.textures[srv::POST_COLOR] = input;
    in.core.Commands().Submit(draw, resources);
}

} // namespace

void PostProcessOutputPass::Setup(PassBuilder& builder) const
{
    // レンダーグラフへの申告: 入力 (m_input) を読み、出力 (m_output) へ書く。
    // 直前までの結果のテクスチャは、ブラックボードの FXAA_INPUT で受け取る。書き手 (合成・TAA・カスタム効果・輪郭) が載らなければ無効ハンドルになる。
    builder.Read(m_input).Write(m_output).ReadBlackboardIfWritten(bbkey::FXAA_INPUT);
}

void PostProcessOutputPass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // レンダーグラフから呼ばれる実行本体。Request したものと同じシェーダーの組み合わせで描く。
    const auto shader = m_filter == Filter::FXAA ? in.postProcessResources.fxaaShader : in.common.copyColorShader;
    DrawPostProcessOutput(in, resources, resources.Target(m_output), shader);
}

FBZZ_DEFINE_PASS_WITH(PostProcessOutputPass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
