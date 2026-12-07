/// @file    StencilShadowVolume.hpp
/// @brief   不透明メッシュから点光源の閉じた影ボリュームを描く。
/// @author  Hasegawa Jin
/// @date    2026-11-29
#pragma once
#include <Graphics/Renderer/State/PipelineRequest.hpp>

namespace fbzz::renderer {
struct RenderPassContext;

/// @brief 点光源の影ボリュームを描く PSO (表裏の集計と、影の画素への照明) を準備段階で要求する。
/// @param[in,out] sink 要求の受け取り口。
/// @param[in] context 光源と HDR の描画先を持つ文脈。ステンシルを持たない HDR や影の光源が無いときは何もしない。
/// @param[in] lightingShader 影の画素へ照明を書くときに使う Deferred ライティングのシェーダー。
/// @note 影ボリュームのシェーダーと PSO 記述は影の持ち主 (ShadowResources) へ作る。Execute の DrawStencilShadowVolumes も同じ資源を使う。
void RequestStencilShadowVolumePipelines(PipelineRequestSink& sink, const RenderPassContext& context,
                                         ResourceHandle<ShaderTag> lightingShader);

/// @brief 現在の HDR 深度に対し、光を遮る表裏面をステンシルへ集計する。
/// @param[in,out] context 光源、ビューおよび描画先を持つ実行中の Deferred パス。
/// @return 影の照明パスを提出する必要がある場合に true。
bool DrawStencilShadowVolumes(RenderPassContext& context);
}
