/// @file    RenderViewExtensions.hpp
/// @brief   Scene の UI・デバッグ描画をビューへ接続する。
/// @author  Hasegawa Jin
/// @date    2026-12-05
#pragma once

namespace fbzz::renderer {
struct ViewPipelineExtensions;
struct DebugDrawCapture;
class ViewCore;
struct RenderViewLayout;
struct RenderSelectionState;
struct SelectionSettings;
}
namespace fbzz::scene {
class Scene;
class RenderPipeline;
struct RenderViewInputs;
struct RenderSystemUIOptions;
struct SceneViewState;
}


namespace fbzz::scene::render_view_detail {

[[nodiscard]] renderer::ViewPipelineExtensions MakeViewPipelineExtensions(RenderPipeline& pipeline,
    const RenderViewInputs& context, renderer::DebugDrawCapture& gizmos, const RenderSystemUIOptions* uiOptions);
/// @brief ビューに属する UI の矩形を選択マスクへ追記する。選択輪郭と UI が有効なビューだけで動く。
/// @note Graphics の文脈にフックを持たせず、Engine の SelectionMask パスが直接呼ぶ。
/// @param[in] view Scene と UI の設定。
/// @param[in] core 描画の記録・資源・カメラ。
/// @param[in] layout 出力の解像度。
/// @param[in] selectionState 選択の輪郭を描くビューか。
/// @param[in] selection 選択された物体の一覧。
void AppendUISelectionMaskIfEnabled(const SceneViewState& view, const renderer::ViewCore& core, const renderer::RenderViewLayout& layout,
    const renderer::RenderSelectionState& selectionState, const renderer::SelectionSettings& selection);

}
