/// @file    MemoryDebugPanel.cpp
/// @brief   Memory Debug の独立ウィンドウ。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <Editor/Panels/Diagnostics/MemoryDebugPanel.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
namespace fbzz::editor {
void MemoryDebugPanel::OnRenderContent(EditorContext& ctx)
{
    DrawMemoryDebug(ctx);
}
}
