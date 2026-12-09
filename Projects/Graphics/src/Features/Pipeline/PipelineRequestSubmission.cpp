/// @file    PipelineRequestSubmission.cpp
/// @brief   入口で集めた PSO の要求を、描画の前に描画スレッドへ送る。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Features/Pipeline/PipelineRequestSubmission.hpp>

#include <Graphics/RHI/IRenderer.hpp>

namespace fbzz::renderer {

void SubmitPipelineRequests(IRenderContext& renderer, ResourceManager& resources, const PipelineRequestSink& sink)
{
    // 入口 (フレームの準備段階) で集めたパイプライン (PSO) の要求を、描画スレッドへまとめて送る。
    // 描画が始まってから PSO を作ると、その場で処理が止まって画面がカクつく。
    // そのため必要な PSO を先に洗い出しておき、描画の直前に一括で依頼する。
    // 呼ばれる時期: 1 フレームの描画コマンドを作る前に、1 回だけ呼ばれる。
    // 要求が 1 つも無ければ、描画スレッドを起こす必要が無いので何もしない。
    if (sink.Requests().empty()) {
        return;
    }
    // 溜まった要求を 1 件ずつ描画側へ渡す。この時点ではまだ作成は始まらず、予約するだけ。
    for (const auto& request : sink.Requests()) {
        renderer.RequestPipeline(request, resources);
    }
    // 予約したものを実際に作成・反映させる。これ以降の描画では、要求した PSO がすぐ使える。
    renderer.FlushPipelineRequests();
}

} // namespace fbzz::renderer
