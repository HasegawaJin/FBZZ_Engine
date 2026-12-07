/// @file    RenderGraph.cpp
/// @brief   RenderGraph 窓口の実装 (Clear と、Plan 済みを保証する Execute)。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Graphics/Frame/RenderGraph/RenderGraph.hpp>

namespace fbzz::renderer {

void RenderGraph::Clear()
{
    m_declaration.Clear();
    m_report = {};
}

bool RenderGraph::Execute(const std::function<void(size_t)>& executePass)
{
    // 前フレームのプランが残っていない (executionOrder 空) 場合は Plan を走らせる。
    if (m_report.executionOrder.empty()) {
        if (!Plan()) {
            return false;
        }
    }

    m_executor.Execute(m_declaration, m_report, executePass);
    return true;
}

} // namespace fbzz::renderer
