/// @file    DX12RendererPipelines.cpp
/// @brief   DX12Renderer の IRenderContext の PSO 要求と、シェーダー再読み込み前の PSO の解放。解決とキャッシュは DX12PipelineResolver。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

#include <Core/Logger/Logger.hpp>

namespace fbzz::renderer {

bool DX12Renderer::PrepareShaderReload()
{
    // シェーダーを再読み込みする直前の後片付け。
    // PSO (パイプラインステートオブジェクト: シェーダーや描画設定をひとまとめにした GPU 用の設定) は
    // 古いシェーダーから作られているので、いったん全部捨てて次の要求で作り直せるようにする。
    // Flush は提出済みのコマンドだけを待つ。記録中の PSO を解放してはならない。
    // コマンドを記録している最中のフレームがあると、そのコマンドが PSO を参照しているので捨てられない。
    // そのため再読み込みは断る。
    if (m_context.GetFrameSync().IsFrameOpen()) {
        FBZZ_LOG_WARN("DX12Renderer: shader reload rejected while a frame is recording");
        return false;
    }
    // GPU に提出済みの作業がすべて終わるまで待つ (Flush)。GPU がまだ使っている PSO を解放すると不具合になる。
    m_context.GetFrameSync().Flush();
    // PSO のキャッシュを破棄する。
    m_pipelines.DiscardPipelines();
    // 記録状態が覚えている「いまセット済みのルートシグネチャ・PSO」を無効にする。
    // 解放した PSO を「まだ設定済み」と思い込んで設定を省略しないようにするため。
    m_recording.InvalidateRootBindings();
    return true;
}

void DX12Renderer::RequestPipeline(const PipelineRequest& request, ResourceManager& resources)
{
    // 描画で使いたい PSO を「作ってほしい」と登録する。実際の生成は FlushPipelineRequests でまとめて行う。
    // PSO の生成は重いので、描画の最中ではなく事前にまとめて行いたい。
    m_pipelines.Request(request, resources);
}

void DX12Renderer::FlushPipelineRequests()
{
    // 登録済みの PSO 要求をまとめて作る (解決は DX12PipelineResolver が行う)。
    m_pipelines.Flush();
}

uint64_t DX12Renderer::GetLatePipelineBuildCount() const
{
    // 描画中に間に合わず、その場で作る羽目になった PSO の数を返す。
    // 多いと描画がカクつく原因になるので、診断・テストで確認する。
    return m_pipelines.GetLateBuildCount();
}

} // namespace fbzz::renderer
