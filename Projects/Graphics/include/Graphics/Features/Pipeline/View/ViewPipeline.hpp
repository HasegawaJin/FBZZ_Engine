/// @file    ViewPipeline.hpp
/// @brief   Scene に依存しない描画構成とホスト拡張の挿入点。
/// @author  Hasegawa Jin
/// @date    2026-09-21
/// @note 組み立ての前に呼ぶ準備は別のヘッダーにある: カスタム効果の振り分けは CustomPostProcessPreparation.hpp、GPU 計測は ViewGpuProfiling.hpp。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Features/Pipeline/Resources/RenderResources.hpp>
#include <Graphics/Features/Pipeline/View/CustomPostProcessPreparation.hpp>
#include <Graphics/Frame/Resources/CommonRenderResources.hpp>
#include <Graphics/Features/Pipeline/View/IRenderExtension.hpp>
#include <functional>
#include <vector>

namespace fbzz::renderer {

/// @note 登録中だけ同期的に呼ぶ。ホストは Scene の参照を自身のパスに閉じ込める。
struct ViewPipelineExtensions {
    std::function<void()> depthDebug; ///< 深度診断表示のパスを登録するフック。
    std::function<void()> selectionMask; ///< 選択された物体のマスク描画を登録するフック。無ければ選択マスクも輪郭 (SelectionOutlinePass) も描かない。
    std::function<void(GraphTargetId)> overlayDebug; ///< 指定した描画先 (LDR チェーンの終端) に重ねる診断表示のフック。
    std::function<void()> ui; ///< ビューに重ねる UI の描画を登録するフック。
    /// @note 登録された拡張の一覧。呼び出しの間だけ借用し、保持しない。空なら拡張が足す処理は何も走らない。
    RenderExtensionList renderExtensions; ///< ビューの準備・構築に差し込む拡張 (IRenderExtension) の一覧。
};

/// @brief 1 ビューの描画パスを、描画計画に沿って pipeline へ登録する。
/// @pre context とビューは登録されたパスの実行終了まで生存すること。
/// @pre PrepareViewRenderPlan で対象ビューの描画計画を解決済みであること。
/// @note options/extensions は保持しない。実行後は BeginBuild でホストのコールバックを破棄する。
/// @note 無効な Plan は登録しない。Reference Path は Raster の照明・TAA を使用しない。
FBZZ_GRAPHICS_API void BuildViewPipeline(RenderPipeline& pipeline, RenderViewInputs& context,
    RenderViewResources& view, CommonRenderResources& shared,
    const ViewPipelineOptions& options, const ViewPipelineExtensions& extensions = {});
}
