/// @file    RenderGraphExecutor.cpp
/// @brief   RenderGraphExecutor の実装 (実行順でのパス呼び出しと計測)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraphExecutor.hpp>

#include <chrono>

namespace fbzz::renderer {

void RenderGraphExecutor::Execute(const RenderGraphDeclaration& declaration,
                                  RenderGraphExecutionReport& report,
                                  const PassRunFn& executePass) const
{
    report.profiles.clear();
    for (size_t passIndex : report.executionOrder) {
        const auto& pass = declaration.Passes()[passIndex];
        if (executePass || pass.execute) {
            const auto start = std::chrono::steady_clock::now();
            if (m_profilerBegin) {
                m_profilerBegin(pass.name);
            }
            if (m_gpuProfilerBegin) {
                m_gpuProfilerBegin(pass.name);
            }

            if (executePass) {
                executePass(passIndex);
            } else {
                pass.execute();
            }

            if (m_gpuProfilerEnd) {
                m_gpuProfilerEnd(pass.name);
            }
            if (m_profilerEnd) {
                m_profilerEnd(pass.name);
            }
            const auto end = std::chrono::steady_clock::now();
            const std::chrono::duration<double, std::milli> elapsed = end - start;
            report.profiles.push_back({ pass.name, elapsed.count() });
            if (m_passCompleted) {
                m_passCompleted(passIndex);
            }
        }
    }
}

} // namespace fbzz::renderer
