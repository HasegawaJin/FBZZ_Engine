/// @file    PipelineRequestSubmission.hpp
/// @brief   フレームのグラフの外で描く撮影 (プローブ・空・ベイク) と準備段階が、描画の前に PSO を作らせる窓口。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note グラフのパス (IRenderPass::RequestPipelines) は RenderPipeline が送る。グラフの外で描く撮影と、パスにならない描画 (カスタムポストプロセス) は、
/// @note 入口で PipelineRequestSink に要求を集め、最初の描画の前にこの関数で描画スレッドへ送る。
/// @note フレームの切れ目の代わりに撮影の切れ目でまとめて作るので、描画中の Submit は作成済みの PSO を探すだけになる。
/// @see Docs/design/graphics-library.md
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/RHI/State/PipelineRequest.hpp>

namespace fbzz::renderer {

class IRenderContext;
class ResourceManager;

/// @brief 集めた要求を描画スレッドへ送り、続けて一括作成 (FlushPipelineRequests) を送る。
/// @param[in,out] renderer 要求の送り先。
/// @param[in] resources 要求のハンドルを解決する管理器。
/// @param[in] sink 入口で集めた要求。空なら何も送らない。
FBZZ_GRAPHICS_API void SubmitPipelineRequests(IRenderContext& renderer, ResourceManager& resources,
                                                     const PipelineRequestSink& sink);

} // namespace fbzz::renderer
