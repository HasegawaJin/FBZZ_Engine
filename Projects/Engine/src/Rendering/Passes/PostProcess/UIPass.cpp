/// @file    UIPass.cpp
/// @brief   UI を最終出力 RT へ合成するパス。
/// @author  Hasegawa Jin
/// @date    2026-09-10
/// @note /// UI は «最終フレームへの合成» なので、どの分岐が最後に Output を書いたかに
/// @note 依存してはいけない。Output を ReadWrite するパスとして登録し、ここで明示的に
/// @note outputRT を束縛する。
#include "UIPass.hpp"
#include <Engine/Rendering/Passes/RenderViewInputs.hpp>
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Rendering/UI/UISystem.hpp>
#include <Graphics/Frame/Resources/ResourceNames.hpp>

namespace fbzz::scene {

void UIPass::Run(renderer::PassResources&, const Inputs& in, renderer::RenderPassOutputs&)
{
    const RenderSystemUIOptions* ui = in.view.uiOptions;
    if (!ui || !ui->enabled || !ui->context) {
        return;
    }

    in.core.Commands().SetRenderTarget(in.core.OutputRT(), in.core.Resources());
    // ポストプロセスの最終 RT はシーン深度を持たない。実寸へ転写してから UI をテストする。
    // Output と HDR の解像度は renderScale によって異なるため、画素番号ではなく UV で写す。
    auto* output = in.core.Resources().Get(in.core.OutputRT());
    ui->context->reversedDepth = output && output->IsReversedZ();
    const bool outputHasDepth = !in.core.OutputRT().IsValid() || in.core.Resources().RenderTargets().GetDepthTexture(in.core.OutputRT()).IsValid();
    ui->context->sceneDepthAvailable = outputHasDepth && UICopySceneDepth(in.core.Commands(), in.core.Resources(), *ui->context,
        in.core.Resources().RenderTargets().GetDepthTexture(in.core.Res().Target(renderer::resname::HDR)), ui->context->reversedDepth);

    // UI はポストプロセス後に outputRT へ直接描くので描画スケールの影響を受けない。
    // 内部解像度を使うと renderScale < 1 でレイアウトだけ縮み、UI が左上に寄る。
    const float uiWidth = ui->viewportWidth > 0.0f
        ? ui->viewportWidth
        : static_cast<float>(in.core.Layout().outputWidth);
    const float uiHeight = ui->viewportHeight > 0.0f
        ? ui->viewportHeight
        : static_cast<float>(in.core.Layout().outputHeight);

    // デバッグ表示の可否は RenderSettings が持つ。UISystem は設定の
    // 所有者を知らない自由関数なので、知っている側が毎フレーム入れる。
    ui->context->showRects = in.view.debugView.showUIRects;
    ui->context->gameplayInput = ui->gameplayInput;

    UISystem(in.view.scene,
             in.core.Commands(),
             in.core.Resources(),
             *ui->context,
             { uiWidth, uiHeight, in.core.GetCamera().m_position, in.core.GetCamera().m_rotation,
               in.core.GetCamera().GetViewProjection(), ui->targetView },
             { ui->mouseInCanvasSpace, ui->mousePressed, in.view.frameCount, in.core.PassInputs().unscaledDeltaTime });
}

} // namespace fbzz::scene
