/// @file    RenderViewExtensions.hpp
/// @brief   Scene の UI・スクリプト・デバッグ描画をビューへ接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#pragma once

namespace fbzz::renderer {
struct ViewPipelineExtensions;
struct DebugDrawCapture;
}
namespace fbzz::scene { class Scene; class RenderPipeline; struct RenderPassContext; struct RenderSystemUIOptions; }


namespace fbzz::scene::render_view_detail {

[[nodiscard]] renderer::ViewPipelineExtensions MakeViewPipelineExtensions(RenderPipeline& pipeline,
    RenderPassContext& context, renderer::DebugDrawCapture& gizmos, const RenderSystemUIOptions* uiOptions);
void BindUISelectionMask(RenderPassContext& context);
void ExecutePreRenderScripts(Scene& scene);
void ExecutePostRenderScripts(Scene& scene);

}
