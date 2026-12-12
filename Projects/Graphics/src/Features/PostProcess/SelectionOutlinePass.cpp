/// @file    SelectionOutlinePass.cpp
/// @brief   選択マスクから輪郭を描き、ポストプロセスのチェーンへ合成するパス。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

void SelectionOutlinePass::Setup(PassBuilder& builder) const
{
    // レンダーグラフへの申告。チェーンの直前の結果 (m_input) と、選択マスク・HDR の深度を読み、輪郭を合成した色を m_output へ書く。
    // 直前の結果のテクスチャはブラックボードの POST_PROCESS_INPUT で受け取る (書き手が載らないビューでも計画は通す)。
    // 書いた結果は FXAA_INPUT で後段 (FXAA またはコピー) へ渡す。
    builder.Read(m_input)
        .Read(resname::SELECTION_MASK)
        .Read(resname::HDR, PassBuilder::Purpose::DEPTH_READ)
        .ReadBlackboardIfWritten(bbkey::POST_PROCESS_INPUT)
        .WriteBlackboard(bbkey::FXAA_INPUT)
        .Write(m_output);
}

void SelectionOutlinePass::Run(PassResources& resources, const Inputs& in, RenderPassOutputs&)
{
    // エディターで選択された物の輪郭を、全画面三角形 1 枚で描く。
    // 選択マスク (選ばれた物だけを塗った画像) の縁を探して線を引き、手前の物に隠れた部分は深度を比べて薄くする。
    // 呼ばれる時期: ポストプロセスのチェーンの終わり近く (カスタム効果の後、FXAA の前)。
    auto& resourceManager = in.core.Resources();
    auto& commands = in.core.Commands();
    const auto output = resources.Target(m_output);
    if (!output.IsValid()) {
        return;
    }

    // 輪郭の色と太さを定数バッファへ書く。
    // シェーダーは内部解像度の画素で幅を数え、その後 UpscalePass が出力の実寸へ引き伸ばす。
    // 描画スケールで太さが変わらないよう、出力の画素で見た幅になるよう換算する。
    OutlineCB outlineData{};
    outlineData.color = {
        in.selection.outlineColor[0],
        in.selection.outlineColor[1],
        in.selection.outlineColor[2],
        in.selection.outlineColor[3]
    };
    const float renderToOutput = in.layout.outputWidth > 0u
        ? static_cast<float>(in.layout.width) / static_cast<float>(in.layout.outputWidth) : 1.0f;
    outlineData.width = in.selection.outlineWidth * renderToOutput;
    resourceManager.Update(in.outline.outlineCB, &outlineData, sizeof(OutlineCB));

    // `SelectionOutline.hlsl` はマスク探索の 1 タップ幅を b5 の texelSize で決める。直前に b5 を書いたパス頼みだと、ポストプロセスチェーンの構成次第で輪郭幅が変わる。
    const PostProcCB outlinePostData = MakeScreenPostProcCB(in.layout.width, in.layout.height);
    resourceManager.Update(in.postProcessResources.postprocCB, &outlinePostData, sizeof(PostProcCB));

    // 描画先を輪郭の出力 (FXAA の前の中継か、チェーンの出力) に切り替える。
    commands.SetRenderTarget(output, resourceManager);

    // 読むテクスチャ: 直前の結果の色 (無ければ LDR)、選択マスクの色と深度、HDR の深度 (隠れているかの比較に使う)。
    DrawCall outlineDC;
    outlineDC.shader = in.outline.selectionOutlineShader;
    outlineDC.pipelineState = in.common.postprocPSO;
    outlineDC.vertexCount = 3;
    outlineDC.constantBuffers[cb::MATERIAL] = in.outline.outlineCB;
    outlineDC.constantBuffers[cb::POSTPROC] = in.postProcessResources.postprocCB;
    auto& targets = resourceManager.RenderTargets();
    const auto previousResult = resources.Blackboard(bbkey::POST_PROCESS_INPUT);
    outlineDC.textures[srv::POST_COLOR] = previousResult.IsValid()
        ? previousResult
        : targets.GetColorTexture(in.core.Res().Target(resname::LDR), 0);
    outlineDC.textures[srv::MASK_COLOR] = targets.GetColorTexture(resources.Target(resname::SELECTION_MASK), 0);
    outlineDC.textures[srv::DEPTH] = targets.GetDepthTexture(in.core.Res().Target(resname::HDR));
    outlineDC.textures[srv::MASK_DEPTH] = targets.GetDepthTexture(resources.Target(resname::SELECTION_MASK));
    commands.Submit(outlineDC, resourceManager);

    // 合成した結果を、後段 (FXAA またはコピー) の入力として公開する。
    resources.Blackboard(bbkey::FXAA_INPUT) = targets.GetColorTexture(output, 0);
}

FBZZ_DEFINE_PASS_WITH(SelectionOutlinePass, FBZZ_GRAPHICS_API);

} // namespace fbzz::renderer
