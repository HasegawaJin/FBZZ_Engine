/// @file    SelectionOutlinePass.cpp
/// @brief   選択マスクから輪郭を描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include "SelectionPasses.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Graphics/RHI/Commands/DrawCall.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::scene {

void ExecuteSelectionOutlinePass(renderer::PassResources& res, const RenderViewInputs& ctx)
{
    if (!ctx.selectionOutlineEnabled) {
        return;
    }

    auto& r = ctx.commands;
    auto& resources = ctx.resources;
    auto& h = ctx.handles;
    const auto& rs = ctx.settings;
    // FXAA がグラフ上でも有効な場合だけ中継へ描く。
    const bool writesIntermediate = rs.postProcess.fxaaEnabled && rs.IsPassEnabled("FXAA");
    const auto output = writesIntermediate ? res.Target(renderer::resname::OUTLINE) : ctx.chainOutputRT;
    if (writesIntermediate && !output.IsValid()) {
        return;
    }

    renderer::OutlineCB outlineData{};
    outlineData.color = {
        rs.selection.outlineColor[0],
        rs.selection.outlineColor[1],
        rs.selection.outlineColor[2],
        rs.selection.outlineColor[3]
    };
    // シェーダーは内部解像度の画素で幅を数え、その後 UpscalePass が出力の実寸へ引き伸ばす。
    // 描画スケールで太さが変わらないよう、出力の画素で見た幅になるよう換算する。
    const float renderToOutput = ctx.outputWidth > 0u
        ? static_cast<float>(ctx.width) / static_cast<float>(ctx.outputWidth) : 1.0f;
    outlineData.width = rs.selection.outlineWidth * renderToOutput;
    resources.Update(h.outlineCB, &outlineData, sizeof(renderer::OutlineCB));

    // `SelectionOutline.hlsl` はマスク探索の 1 タップ幅を b5 の texelSize で決める。直前に b5 を書いたパス頼みだと、ポストプロセスチェーンの構成次第で輪郭幅が変わる。
    const renderer::PostProcCB outlinePostData = renderer::MakeScreenPostProcCB(ctx.width, ctx.height);
    resources.Update(h.postprocCB, &outlinePostData, sizeof(renderer::PostProcCB));

    r.SetRenderTarget(output, resources);

    renderer::DrawCall outlineDC;
    outlineDC.shader = h.selectionOutlineShader;
    outlineDC.pipelineState = h.postprocPSO;
    outlineDC.vertexCount = 3;
    outlineDC.constantBuffers[renderer::cb::MATERIAL] = h.outlineCB;
    outlineDC.constantBuffers[renderer::cb::POSTPROC] = h.postprocCB;
    const auto previousResult = res.Blackboard(renderer::bbkey::POST_PROCESS_INPUT);
    outlineDC.textures[renderer::srv::POST_COLOR] = previousResult.IsValid()
        ? previousResult
        : resources.RenderTargets().GetColorTexture(ctx.Res().Target(renderer::resname::LDR), 0);
    outlineDC.textures[renderer::srv::MASK_COLOR] = resources.RenderTargets().GetColorTexture(res.Target(renderer::resname::SELECTION_MASK), 0);
    outlineDC.textures[renderer::srv::DEPTH] = resources.RenderTargets().GetDepthTexture(ctx.Res().Target(renderer::resname::HDR));
    outlineDC.textures[renderer::srv::MASK_DEPTH] = resources.RenderTargets().GetDepthTexture(res.Target(renderer::resname::SELECTION_MASK));
    r.Submit(outlineDC, resources);

    res.Blackboard(renderer::bbkey::FXAA_INPUT) = resources.RenderTargets().GetColorTexture(output, 0);
}

} // namespace fbzz::scene
