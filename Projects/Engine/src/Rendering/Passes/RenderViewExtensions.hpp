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
/// @brief ビューに属する UI の矩形を選択マスクへ追記する。選択輪郭と UI が有効なビューだけで動く。
/// @note Graphics の文脈にフックを持たせず、Engine の SelectionMask パスが直接呼ぶ。
void AppendUISelectionMaskIfEnabled(RenderPassContext& context);
void ExecutePreRenderScripts(Scene& scene);
void ExecutePostRenderScripts(Scene& scene);

}
