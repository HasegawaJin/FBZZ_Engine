/// @file    DX12PipelineResolver.cpp
/// @brief   描画の PSO の要求・解決。描画先の資源から PSO の鍵に要る値を読む。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12PipelineResolver.hpp"

#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include "Pipeline/DX12PipelineState.hpp"
#include "Pipeline/DX12Shader.hpp"
#include "Resources/DX12RenderTarget.hpp"

namespace fbzz::renderer {

namespace {
/// @brief 描画先の資源から、PSO の鍵に要る値を読み取る。
/// @param[in] target 束縛中または要求された描画先。
DX12TargetObservation ObserveTarget(const DX12RenderTarget& target)
{
    // PSO は描画先のフォーマットや深度の向きに合わせて作る必要があるので、描画先から必要な値だけを抜き出す。
    DX12TargetObservation observation;
    observation.colorFormat = target.GetColorFormat();
    observation.colorCount = target.GetColorCount();
    observation.reversedZ = target.IsReversedZ();
    observation.withStencil = target.HasStencil();
    return observation;
}

} // namespace

bool DX12PipelineResolver::Initialize(ID3D12Device* device, bool bindlessEnabled)
{
    // PSO キャッシュを初期化する。bindless を使うかどうかで、PSO に使うルートシグネチャが変わる。
    return m_cache.Initialize(device, bindlessEnabled);
}

void DX12PipelineResolver::Shutdown()
{
    // PSO キャッシュを破棄して終了する。
    m_cache.Shutdown();
}

ID3D12PipelineState* DX12PipelineResolver::ResolveDraw(const DrawCall& call, const DX12Shader& shader,
    const DX12PipelineState& state, const DX12RenderTarget* target, uint32_t explicitColorCount)
{
    // 描画コール 1 回分に使う PSO (シェーダーと描画設定を束ねた GPU 用の設定) を決める。描画の直前に呼ばれる。
    // まず事前に作っておいた PSO を探し、無いときだけその場で作る。
    // 描画先があれば、PSO の鍵に要る値 (色フォーマット・MRT 数など) を読み取る。
    const auto observation = target ? std::optional<DX12TargetObservation>{ObserveTarget(*target)} : std::nullopt;
    // メッシュシェーダー (頂点シェーダーの代わりに頂点・プリミティブをまとめて生成する新しい方式) で描くかを判定する。
    const bool meshShader = call.meshGroupCountX > 0;
    // シェーダー・ブレンド/深度設定・トポロジー・描画先の情報から、PSO を区別するための鍵を作る。
    const auto inputs = MakeDrawInputs(&shader, state.GetDesc(), call.topology, meshShader, explicitColorCount,
                                       observation ? &*observation : nullptr);
    // 鍵を作れない (描画先が不明など) ときは PSO を決められないので nullptr を返す。
    if (!inputs) {
        return nullptr;
    }
    // 準備段階で作った PSO を探す。無いときだけ旧経路で作り、作ったパスは台帳が数える。
    if (auto* prepared = m_cache.Find(*inputs)) {
        return prepared;
    }
    // 事前に作られていなかった場合の旧経路。メッシュシェーダー用と通常用で PSO の作り方が違う。
    if (meshShader) {
        return m_cache.GetOrCreateMesh(shader, state.GetDesc(), call.topology, inputs->renderTargetFormat,
                                       inputs->renderTargetCount, inputs->reversedZ, inputs->withStencil);
    }
    return m_cache.GetOrCreate(shader, state.GetDesc(), call.topology, inputs->renderTargetFormat,
                               inputs->renderTargetCount, inputs->reversedZ, inputs->withStencil);
}

void DX12PipelineResolver::Request(const PipelineRequest& request, ResourceManager& resources)
{
    // 「この条件の PSO が後で要る」という要求を受けて、生成の予約をする。ロード中などの描画前に呼ばれる。
    // 要求に書かれたハンドルから、シェーダーと描画設定の実体を引く。引けなければ何もしない。
    auto* shader = static_cast<DX12Shader*>(resources.Get(request.shader));
    auto* state = static_cast<DX12PipelineState*>(resources.Get(request.pipelineState));
    if (!shader || !state) {
        return;
    }

    // layout があれば資源を引かない。無ければ target から決め、描画先が解決できない要求は捨てる。
    // 描画先の情報の出どころは 2 通りある。layout が明示されていればそれを使い、無ければ描画先の資源から読む。
    std::optional<DX12TargetObservation> observation;
    if (!request.layout && request.target.IsValid()) {
        const auto* target = static_cast<const DX12RenderTarget*>(resources.Get(request.target));
        if (!target) {
            return;
        }
        observation = ObserveTarget(*target);
    }
    // 要求から PSO の鍵を作る。
    const auto inputs = MakeRequestInputs(shader, state->GetDesc(), request.topology, request.meshShader,
        request.layout ? &*request.layout : nullptr, observation ? &*observation : nullptr);
    if (!inputs) {
        return;
    }
    // 鍵をキャッシュへ登録する。実際の生成は Flush でまとめて行われる。
    m_cache.Request(*inputs);
}

void DX12PipelineResolver::Flush()
{
    // 登録済みの要求をまとめて PSO として生成する。
    m_cache.Flush();
}

uint64_t DX12PipelineResolver::GetLateBuildCount() const
{
    // 描画中に間に合わず、その場で作った PSO の数を返す (診断用)。
    return m_cache.GetLateBuildCount();
}

} // namespace fbzz::renderer
