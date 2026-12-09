/// @file    DX12RendererProfiler.cpp
/// @brief   DX12Renderer の IGpuProfiler の実装。計測そのものは DX12GpuProfiler が行い、ここは PSO の診断パス名との連動だけを持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

namespace fbzz::renderer {

void DX12Renderer::GpuProfBeginFrame()
{
    // GPU 時間の計測 (プロファイラー) の窓口。計測の本体は DX12GpuProfiler が持ち、ここは呼び出しを取り次ぐだけ。
    // フレーム単位の旧 API は互換のため残っている空実装。
    // 旧 API は互換 no-op。物理 BeginFrame だけが query 領域を開始する。
}

void DX12Renderer::GpuProfBeginPass(const char* name)
{
    // パス (描画のひとまとまり、例: シャドウ・ライティング) の GPU 時間の計測を始める。
    // 描画中に作られた PSO をどのパスが作ったか数えられるよう、現在のパス名を覚える。
    m_pipelines.SetDiagnosticPassName(name ? name : "");
    // タイムスタンプクエリ (GPU に「いまの時刻」を書き込ませる命令) をコマンドリストへ記録する。
    m_gpuProfiler.BeginPass(name);
}

void DX12Renderer::GpuProfEndPass(const char* name)
{
    // パスの計測を終える。診断用のパス名も空へ戻す。
    m_pipelines.SetDiagnosticPassName({});
    m_gpuProfiler.EndPass(name);
}

void DX12Renderer::GpuProfEndFrame()
{
    // フレーム単位の旧 API。互換のため残る空実装。
    // 旧 API は互換 no-op。Resolve と提出 Fence の捕捉は物理 EndFrame に閉じる。
}

void DX12Renderer::GpuProfCollect()
{
    // GPU が書き終えた計測結果を CPU 側へ読み出す。数フレーム前の結果が対象。
    m_gpuProfiler.Collect();
}

bool DX12Renderer::GpuProfBeginView(const GpuProfilerViewMetadata& metadata)
{
    // カメラ (ビュー) ごとの計測区間を始める。成功したかを返す。
    return m_gpuProfiler.BeginView(metadata);
}

void DX12Renderer::GpuProfEndView()
{
    // カメラ (ビュー) ごとの計測区間を終える。
    m_gpuProfiler.EndView();
}

} // namespace fbzz::renderer
