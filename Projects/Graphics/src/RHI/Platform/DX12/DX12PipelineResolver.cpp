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
    // 先回りで作った PSO を引く。作成中なら待ち、誰も作っていなければその場で作る (作ったパスはキャッシュが数える)。
    return m_cache.GetOrCreate(*inputs);
}

void DX12PipelineResolver::PrecompileDraw(const DrawCall& call, const DX12Shader& shader,
    const DX12PipelineState& state, const DX12RenderTarget* target, uint32_t explicitColorCount)
{
    // ResolveDraw と同じ規則で鍵を作り、作成をワーカーで始める。鍵が同じなので、描画のときはこの作成を待つか、完成品を引く。
    const auto observation = target ? std::optional<DX12TargetObservation>{ObserveTarget(*target)} : std::nullopt;
    const auto inputs = MakeDrawInputs(&shader, state.GetDesc(), call.topology, call.meshGroupCountX > 0,
                                       explicitColorCount, observation ? &*observation : nullptr);
    if (inputs) {
        m_cache.Precompile(*inputs);
    }
}

uint64_t DX12PipelineResolver::GetLateBuildCount() const
{
    // 描画中に間に合わず、その場で作った PSO の数を返す (診断用)。
    return m_cache.GetLateBuildCount();
}

} // namespace fbzz::renderer
