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
#include <Graphics/Pipeline/View/ViewPipeline.hpp>
#include <Graphics/Renderer/Diagnostics/DebugDraw.hpp>
#include <Engine/Scene/Rendering/SceneRenderState.hpp>

namespace fbzz::scene {

namespace {

/// @pre パイプラインの実行が終わるまで passCtx と scriptGizmoCapture は有効であること。
void AppendUISelectionMask(RenderPassContext& context)
{
    const auto& ui = *context.uiOptions;
    const auto width = ui.viewportWidth > 0.0f ? ui.viewportWidth : static_cast<float>(context.outputWidth);
    const auto height = ui.viewportHeight > 0.0f ? ui.viewportHeight : static_cast<float>(context.outputHeight);
    const RenderSelectionLookup selection(context.settings.selectedObjects);
    const auto& camera = context.camera;
    UISelectionMaskSystem(context.scene, context.renderer, context.resources, *ui.context, width, height,
        [&selection](GameObject& object) { return selection.Contains(object.GetID()); },
        camera.m_position, camera.m_rotation, camera.GetViewProjection(), ui.targetView);
}

}

namespace render_view_detail {

renderer::ViewPipelineExtensions MakeViewPipelineExtensions(
    RenderPipeline& pipeline, RenderPassContext& context, renderer::DebugDrawCapture& gizmos,
    const RenderSystemUIOptions* uiOptions)
{
    renderer::ViewPipelineExtensions extensions;
    extensions.selectionMask = [&pipeline] { pipeline.AddPass<SelectionMaskPass>(); };
    extensions.selectionOutline = [&context](renderer::PassResources& resources) {
        ExecuteSelectionOutlinePass(resources, context);
    };
    extensions.depthDebug = [&pipeline, &context, &gizmos] {
        context.scene.RenderState().TickScriptDebugDrawCommands(context.deltaTime);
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

void AppendUISelectionMaskIfEnabled(RenderPassContext& context)
{
    // 選択輪郭を描かないビューは SelectionMask 自体が走らないため、UI の有効条件だけを見る。
    const auto* ui = context.uiOptions;
    if (context.selectionOutlineEnabled && ui && ui->enabled && ui->context) {
        AppendUISelectionMask(context);
    }
}

}

RenderPipeline::~RenderPipeline()
{
    m_pipeline.BeginBuild();
}

const renderer::ProjectRayQueryScene& RenderPipeline::RequestRayQueryScene()
{
    if (m_rayQueryScene.status == renderer::ProjectRayQueryStatus::NOT_REQUESTED) {
        auto& shared = m_context.resources.Rendering().Shared();
        m_rayQueryScene = renderer::PrepareProjectRayQueryScene(m_context, shared, true);
        m_rayQueryScene.DeclareResources(m_pipeline, m_context.resources);
    }
    return m_rayQueryScene;
}

}
