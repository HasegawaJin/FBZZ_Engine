/// @file    GeometryPipelineRequests.hpp
/// @brief   メッシュ描画パスが準備段階で出す PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
///
/// @note 要求は Execute の描画ループと同じ条件で材質を拾う。視錐台・遮蔽の判定は Execute 側で行うため要求は上位集合になる。
#pragma once
#include <Graphics/Renderer/State/PipelineRequest.hpp>

namespace fbzz::renderer {

struct RenderPassContext;

/// @brief Forward の不透明メッシュ描画 (材質ごとのシェーダーと PSO) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿を持つ文脈。RenderInputs が未抽出なら何もしない。
void RequestForwardOpaquePipelines(PipelineRequestSink& sink, const RenderPassContext& ctx);

/// @brief Deferred の GBuffer メッシュ描画 (固定の GBuffer シェーダーと材質ごとの PSO) を要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] ctx 描画対象の RenderInputs と描画先の登録簿を持つ文脈。RenderInputs が未抽出なら何もしない。
void RequestGBufferPipelines(PipelineRequestSink& sink, const RenderPassContext& ctx);

} // namespace fbzz::renderer
