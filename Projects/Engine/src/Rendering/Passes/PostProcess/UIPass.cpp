/// @file    UIPass.cpp
/// @brief   UI を最終出力 RT へ合成するパス。
/// @author  Hasegawa Jin
/// @date    2026-09-10
/// @note /// UI は «最終フレームへの合成» なので、どの分岐が最後に Output を書いたかに
/// @note 依存してはいけない。Output を ReadWrite するパスとして登録し、ここで明示的に
/// @note outputRT を束縛する。
#include "UIPass.hpp"
#include <Engine/Rendering/Passes/RenderPassContext.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Graphics/Pipeline/Resources/ResourceNames.hpp>

namespace fbzz::scene {

void UIPass::Execute(renderer::PassResources&, RenderPassContext& ctx)
{
    const RenderSystemUIOptions* ui = ctx.uiOptions;
    if (!ui || !ui->enabled || !ui->context) {
        return;
    }

    ctx.renderer.SetRenderTarget(ctx.outputRT, ctx.resources);
    // ポストプロセスの最終 RT はシーン深度を持たない。実寸へ転写してから UI をテストする。
    // Output と HDR の解像度は renderScale によって異なるため、画素番号ではなく UV で写す。
    auto* output = ctx.resources.Get(ctx.outputRT);
    ui->context->reversedDepth = output && output->IsReversedZ();
    const bool outputHasDepth = !ctx.outputRT.IsValid() || ctx.resources.GetDepthTexture(ctx.outputRT).IsValid();
    ui->context->sceneDepthAvailable = outputHasDepth && UICopySceneDepth(ctx.renderer, ctx.resources, *ui->context,
        ctx.resources.GetDepthTexture(ctx.Res().Target(renderer::resname::HDR)), ui->context->reversedDepth);

    // UI はポストプロセス後に outputRT へ直接描くので描画スケールの影響を受けない。
    // 内部解像度を使うと renderScale < 1 でレイアウトだけ縮み、UI が左上に寄る。
    const float uiWidth = ui->viewportWidth > 0.0f
        ? ui->viewportWidth
        : static_cast<float>(ctx.outputWidth);
    const float uiHeight = ui->viewportHeight > 0.0f
        ? ui->viewportHeight
        : static_cast<float>(ctx.outputHeight);

    // デバッグ表示の可否は RenderSettings が持つ。UISystem は設定の
    // 所有者を知らない自由関数なので、知っている側が毎フレーム入れる。
    ui->context->showRects = ctx.debugView.showUIRects;
    ui->context->gameplayInput = ui->gameplayInput;

    UISystem(ctx.scene,
             ctx.renderer,
             ctx.resources,
             *ui->context,
             uiWidth,
             uiHeight,
             ui->mouseInCanvasSpace,
             ui->mousePressed,
             ctx.camera.m_position,
             ctx.camera.m_rotation,
             ctx.camera.GetViewProjection(),
             ui->targetView,
             ctx.frameCount,
             ctx.unscaledDeltaTime);
}

} // namespace fbzz::scene
