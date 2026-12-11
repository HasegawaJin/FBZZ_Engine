/// @file    RenderViewExtensions.cpp
/// @brief   Scene 側の描画パスとライフサイクルを Graphics に接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#include "RenderViewExtensions.hpp"
#include "Debug/DebugPasses.hpp"
#include "Debug/SelectionPasses.hpp"
#include "PostProcess/UIPass.hpp"
#include <Engine/Rendering/RenderSystem.hpp>
#include <Engine/Rendering/Passes/RenderPipeline.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Graphics/Features/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/RHI/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>
#include <Graphics/Frame/Passes/ViewCore.hpp>
#include <Graphics/Frame/View/RenderSettings.hpp>

namespace fbzz::scene {

namespace {

/// @pre パイプラインの実行が終わるまで passCtx と scriptGizmoCapture は有効であること。
void AppendUISelectionMask(const SceneViewState& view, const renderer::ViewCore& core, const renderer::RenderViewLayout& layout,
    const renderer::SelectionSettings& selectionSettings)
{
    const auto& ui = *view.uiOptions;
    const auto width = ui.viewportWidth > 0.0f ? ui.viewportWidth : static_cast<float>(layout.outputWidth);
    const auto height = ui.viewportHeight > 0.0f ? ui.viewportHeight : static_cast<float>(layout.outputHeight);
    const RenderSelectionLookup selection(selectionSettings.selectedObjects);
    const auto& camera = core.GetCamera();
    UISelectionMaskSystem(view.scene, core.Commands(), core.Resources(), *ui.context,
        { width, height, camera.m_position, camera.m_rotation, camera.GetViewProjection(), ui.targetView },
        [&selection](GameObject& object) { return selection.Contains(object.GetID()); });
}

}

namespace render_view_detail {

renderer::ViewPipelineExtensions MakeViewPipelineExtensions(
    RenderPipeline& pipeline, const RenderViewInputs& context, renderer::DebugDrawCapture& gizmos,
    const RenderSystemUIOptions* uiOptions)
{
    renderer::ViewPipelineExtensions extensions;
    extensions.selectionMask = [&pipeline] { pipeline.AddPass<SelectionMaskPass>(); };
    extensions.selectionOutline = [&context](renderer::PassResources& resources) {
        ExecuteSelectionOutlinePass(resources, context);
    };
    extensions.depthDebug = [&pipeline, &context, &gizmos] {
        CaptureScriptGizmos(context, gizmos);
        RegisterDepthDebugPasses(pipeline, gizmos);
    };
    extensions.overlayDebug = [&pipeline, &gizmos](const char* output) {
        RegisterOverlayDebugPasses(pipeline, output, gizmos);
    };
    if (uiOptions && uiOptions->enabled && uiOptions->context) {
        extensions.ui = [&pipeline] { pipeline.AddPass<UIPass>(); };
    }
    return extensions;
}

void AppendUISelectionMaskIfEnabled(const SceneViewState& view, const renderer::ViewCore& core, const renderer::RenderViewLayout& layout,
    const renderer::RenderSelectionState& selectionState, const renderer::SelectionSettings& selection)
{
    // 選択輪郭を描かないビューは SelectionMask 自体が走らないため、UI の有効条件だけを見る。
    const auto* ui = view.uiOptions;
    if (selectionState.selectionOutlineEnabled && ui && ui->enabled && ui->context) {
        AppendUISelectionMask(view, core, layout, selection);
    }
}

}

RenderPipeline::~RenderPipeline()
{
    m_pipeline.BeginBuild();
}

}
