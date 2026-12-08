/// @file    ProfilerWidgets.hpp
/// @brief   パネル表示から独立した診断履歴と既存表示部品。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <memory>
namespace fbzz::editor {
struct EditorContext;
struct ProfilerViewState;
class OperatorRegistry;
/// @note 所有履歴を差分投影する。非表示でもスパイク検出を続け、Freeze 中は派生表示を固定する。
/// @see Docs/design/profiler.md 履歴と CPU/GPU の対応契約。
void TickProfilerWidgets(EditorContext& ctx);
/// @brief 診断表示の UI 状態を作る。EditorApp が所有し、EditorContext::profilerView へ渡す。
[[nodiscard]] std::shared_ptr<ProfilerViewState> CreateProfilerViewState();
/// @note プロジェクト切り替え・終了時に表示状態と派生行を捨てる。
void ResetProfilerWidgets(ProfilerViewState& state);
void RegisterProfilerViewOperators(OperatorRegistry& registry);
void DrawPerformanceCpu(EditorContext& ctx);
void DrawPerformanceRendering(EditorContext& ctx);
void DrawMemoryDebug(EditorContext& ctx);
}
