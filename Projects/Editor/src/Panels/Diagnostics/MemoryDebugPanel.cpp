/// @file    MemoryDebugPanel.cpp
/// @brief   Memory Debug の独立ウィンドウ。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#include <Editor/Panels/Diagnostics/MemoryDebugPanel.hpp>
#include <Editor/Profiler/ProfilerWidgets.hpp>
#include <Editor/Profiler/ProfilerHistory.hpp>
#include <Editor/Project/EditorSettings.hpp>
namespace fbzz::editor {
void MemoryDebugPanel::OnLoadSettings(const EditorSettings& settings) { SetMemoryHistoryRecording(settings.profiler.memoryRecording); }
void MemoryDebugPanel::OnSaveSettings(EditorSettings& settings) const { settings.profiler.memoryRecording = IsMemoryHistoryRecording(); }
void MemoryDebugPanel::OnRenderContent(EditorContext& ctx) { DrawMemoryDebug(ctx); }
}
