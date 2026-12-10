/// @file    DX12RendererPipelines.cpp
/// @brief   DX12Renderer の IRenderContext の PSO 要求と、シェーダー再読み込み前の PSO の解放。解決とキャッシュは DX12PipelineResolver。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12RenderTarget.hpp"
#include <Core/Logger/Logger.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>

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

void DX12Renderer::PrecompileDraw(const DrawCall& call, const DrawTargetBinding& target, ResourceManager& resources)
{
    // 生産側スレッドで、描画のときと同じ規則で PSO の鍵を作り、作成をワーカーで始める。
    // 引けない資源があれば何もしない (描画のときに改めて判定され、必要ならその場で作る)。
    auto* shader = static_cast<DX12Shader*>(resources.Get(call.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(call.pipelineState));
    if (!shader || !state) {
        return;
    }
    const DX12RenderTarget* bound = nullptr;
    if (target.target.IsValid()) {
        bound = static_cast<const DX12RenderTarget*>(resources.Get(target.target));
        if (!bound) {
            return;
        }
    }
    m_pipelines.PrecompileDraw(call, *shader, *state, bound, target.explicitColorCount);
}

void DX12Renderer::SetPipelineCacheFile(const std::filesystem::path& path)
{
    m_pipelines.GetCache().SetPersistentFile(path);
}

uint64_t DX12Renderer::GetLatePipelineBuildCount() const
{
    // 描画中に間に合わず、その場で作る羽目になった PSO の数を返す。
    // 多いと描画がカクつく原因になるので、診断・テストで確認する。
    return m_pipelines.GetLateBuildCount();
}

} // namespace fbzz::renderer
