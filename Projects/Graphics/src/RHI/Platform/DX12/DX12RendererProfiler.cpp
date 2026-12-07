/// @file    DX12RendererProfiler.cpp
/// @brief   DX12Renderer の IGpuProfiler の実装。計測そのものは DX12GpuProfiler が行い、ここは PSO の診断パス名との連動だけを持つ。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "DX12Renderer.hpp"

namespace fbzz::renderer {

void DX12Renderer::GpuProfBeginFrame()
{
    // 旧 API は互換 no-op。物理 BeginFrame だけが query 領域を開始する。
}

void DX12Renderer::GpuProfBeginPass(const char* name)
{
    // 描画中に作られた PSO をどのパスが作ったか数えられるよう、現在のパス名を覚える。
    m_pipelines.SetDiagnosticPassName(name ? name : "");
    m_gpuProfiler.BeginPass(name);
}

void DX12Renderer::GpuProfEndPass(const char* name)
{
    m_pipelines.SetDiagnosticPassName({});
    m_gpuProfiler.EndPass(name);
}

void DX12Renderer::GpuProfEndFrame()
{
    // 旧 API は互換 no-op。Resolve と提出 Fence の捕捉は物理 EndFrame に閉じる。
}

void DX12Renderer::GpuProfCollect()
{
    m_gpuProfiler.Collect();
}

bool DX12Renderer::GpuProfBeginView(const GpuProfilerViewMetadata& metadata)
{
    return m_gpuProfiler.BeginView(metadata);
}

void DX12Renderer::GpuProfEndView()
{
    m_gpuProfiler.EndView();
}

} // namespace fbzz::renderer
