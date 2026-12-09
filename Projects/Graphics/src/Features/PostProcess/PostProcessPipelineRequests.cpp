/// @file    PostProcessPipelineRequests.cpp
/// @brief   全画面三角形で描くポストプロセスの PSO 要求。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/Passes/RenderPassContext.hpp>
#include "PostProcessGraphPasses.hpp"

namespace fbzz::renderer {

void RequestFullscreenPipeline(PipelineRequestSink& sink, const RenderPassContext& context,
                               ResourceHandle<ShaderTag> shader, ResourceHandle<RenderTargetTag> target)
{
    // ポストプロセスの 1 パス分の「この組み合わせのパイプラインを使いたい」という要求を溜める。
    // パイプライン (PSO) は、シェーダー・ブレンド・深度設定などを 1 つにまとめた GPU の描画設定で、作るのに時間がかかる。
    // そこで描画の前に要求を集めておき、まとめて作成してもらう (SubmitPipelineRequests が送る)。
    // 全画面三角形: 画面全体を覆う大きな三角形 1 枚を描き、ピクセルシェーダーで全ピクセルに処理をかける、ポストプロセスの定番の手法。
    // 呼ばれる時期: 各ポストプロセスパスが、フレームの描画を始める前の準備段階で呼ぶ。
    // ポストプロセスの描画は共通の PSO 記述 (postprocPSO) と既定のトポロジーで全画面三角形を描く。
    // 要求の中身: どのシェーダーを使い、どの描画先 (レンダーターゲット) に書くか。
    PipelineRequest request;
    request.shader = shader;
    request.pipelineState = context.handles.postprocPSO;
    request.target = target;
    // 受け皿 (sink) に登録する。ここでは作成せず、あとでまとめて GPU へ依頼される。
    sink.Add(request);
}

} // namespace fbzz::renderer
