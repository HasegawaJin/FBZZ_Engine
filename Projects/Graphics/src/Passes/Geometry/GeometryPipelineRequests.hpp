/// @file    GeometryPipelineRequests.hpp
/// @brief   メッシュ描画パスが準備段階で出す PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求は Execute の描画ループと同じ条件で材質を拾う。視錐台・遮蔽の判定は Execute 側で行うため要求は上位集合になる。
#pragma once
#include <Graphics/Api.hpp>
#include <Graphics/Renderer/Geometry/GeometryRoute.hpp>
#include <Graphics/Renderer/State/PipelineRequest.hpp>

namespace fbzz::renderer {

struct RenderPassContext;

/// @brief (シェーダー, PSO 記述, 描画先) の 3 つ組を 1 件の要求として足す。トポロジーは既定の三角形リスト。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] shader 描画に使うシェーダー。無効なら何もしない。
/// @param[in] pipelineState 描画に使う PSO 記述。無効なら何もしない。
/// @param[in] target 描画先。無効ならバックバッファを意味するので、描画先が後から作られるパスは有効なときだけ渡すこと。
FBZZ_GRAPHICS_API void RequestDrawPipeline(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                                           ResourceHandle<PipelineStateTag> pipelineState, ResourceHandle<RenderTargetTag> target);

/// @brief (シェーダー, PSO 記述) の組を、描画先の構成を値で指定して要求する。トポロジーは既定の三角形リスト。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] shader 描画に使うシェーダー。無効なら何もしない。
/// @param[in] pipelineState 描画に使う PSO 記述。無効なら何もしない。
/// @param[in] layout 描画先の構成。描画先が後から作られるパス (初回フレームは未作成) でも要求できる。
/// @note layout は描画時に実際に束縛される描画先と同じ構成にすること (PipelineTargetLayout::FromDesc に Ensure と同じ desc を渡す)。
FBZZ_GRAPHICS_API void RequestDrawPipelineWithLayout(PipelineRequestSink& sink, ResourceHandle<ShaderTag> shader,
                                                    ResourceHandle<PipelineStateTag> pipelineState,
                                                    const PipelineTargetLayout& layout);

/// @brief Forward 経路の材質メッシュ (不透明または透明) が HDR へ描く PSO を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿を持つ文脈。RenderInputs が未抽出なら何もしない。
/// @param[in] route 対象の経路。Execute の SubmitForwardRoute と同じ条件で材質を拾う。
/// @param[in] waterfalls 滝の面だけを対象にするか。
void RequestForwardRoutePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx, GeometryRoute route,
                                  bool waterfalls);

/// @brief Forward の不透明メッシュ描画 (材質ごとのシェーダーと PSO) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿を持つ文脈。RenderInputs が未抽出なら何もしない。
void RequestForwardOpaquePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx);

/// @brief Deferred の GBuffer メッシュ描画 (固定の GBuffer シェーダーと材質ごとの PSO) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿を持つ文脈。RenderInputs が未抽出なら何もしない。
void RequestGBufferPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx);

} // namespace fbzz::renderer
