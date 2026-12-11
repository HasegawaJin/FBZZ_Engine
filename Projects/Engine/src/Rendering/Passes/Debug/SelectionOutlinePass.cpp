/// @file    SelectionOutlinePass.cpp
/// @brief   選択マスクから輪郭を描く。
/// @author  Hasegawa Jin
/// @date    2026-06-18
#include <Graphics/RHI/Commands/ShaderBindingSlots.hpp>
#include <Graphics/Frame/Constants/PostProcessConstantsCB.hpp>
#include <Graphics/Frame/Passes/Blackboard/PostProcessBlackboardKeys.hpp>
#include <Graphics/Frame/Constants/SelectionConstantsCB.hpp>
#include "SelectionPasses.hpp"
#include <Graphics/Features/Geometry/OutlineMaskResources.hpp>
#include <Graphics/Features/PostProcess/PostProcessResources.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Frame/Passes/PassPartSource.hpp>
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
    const auto& post = renderer::ReadPart<renderer::PostProcessResources>(ctx);
    const auto& outline = renderer::ReadPart<renderer::OutlineMaskResources>(ctx);
    const auto& postSettings = renderer::ReadPart<renderer::PostProcessSettings>(ctx);
    const auto& graphSettings = renderer::ReadPart<renderer::RenderGraphSettings>(ctx);
    const auto& selectionSettings = renderer::ReadPart<renderer::SelectionSettings>(ctx);
    // FXAA がグラフ上でも有効な場合だけ中継へ描く。
    const bool writesIntermediate = postSettings.fxaaEnabled && graphSettings.IsPassEnabled("FXAA");
    const auto output = writesIntermediate ? res.Target(renderer::resname::OUTLINE) : ctx.chainOutputRT;
    if (writesIntermediate && !output.IsValid()) {
        return;
    }

    renderer::OutlineCB outlineData{};
    outlineData.color = {
        selectionSettings.outlineColor[0],
        selectionSettings.outlineColor[1],
        selectionSettings.outlineColor[2],
        selectionSettings.outlineColor[3]
    };
    // シェーダーは内部解像度の画素で幅を数え、その後 UpscalePass が出力の実寸へ引き伸ばす。
    // 描画スケールで太さが変わらないよう、出力の画素で見た幅になるよう換算する。
    const float renderToOutput = ctx.outputWidth > 0u
        ? static_cast<float>(ctx.width) / static_cast<float>(ctx.outputWidth) : 1.0f;
    outlineData.width = selectionSettings.outlineWidth * renderToOutput;
    resources.Update(outline.outlineCB, &outlineData, sizeof(renderer::OutlineCB));

    // `SelectionOutline.hlsl` はマスク探索の 1 タップ幅を b5 の texelSize で決める。直前に b5 を書いたパス頼みだと、ポストプロセスチェーンの構成次第で輪郭幅が変わる。
    const renderer::PostProcCB outlinePostData = renderer::MakeScreenPostProcCB(ctx.width, ctx.height);
    resources.Update(post.postprocCB, &outlinePostData, sizeof(renderer::PostProcCB));

    r.SetRenderTarget(output, resources);

    renderer::DrawCall outlineDC;
    outlineDC.shader = outline.selectionOutlineShader;
    outlineDC.pipelineState = renderer::ReadPart<renderer::CommonRenderResources>(ctx).postprocPSO;
    outlineDC.vertexCount = 3;
    outlineDC.constantBuffers[renderer::cb::MATERIAL] = outline.outlineCB;
    outlineDC.constantBuffers[renderer::cb::POSTPROC] = post.postprocCB;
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
