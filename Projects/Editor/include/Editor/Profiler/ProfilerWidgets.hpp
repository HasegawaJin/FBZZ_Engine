/// @file    ProfilerWidgets.hpp
/// @brief   Profiler の表示状態の生成・毎フレーム更新と、開くタブの指定。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <memory>

namespace fbzz::editor {
struct EditorContext;
struct ProfilerViewState;
class OperatorRegistry;

/// @brief Profiler のタブ。
enum class ProfilerTab {
    CPU,          ///< メインスレッドの処理時間。
    GPU,          ///< 描画パスごとの GPU 時間。
    SCRIPTS,      ///< C# スクリプトの型・コールバック・実体ごとの時間。
    MEMORY,       ///< メモリの使用量と、増え続けているリソース。
    RENDER_STATS, ///< 描画数・カリング・描画グラフの構成。
};

/// @note 所有履歴を差分投影する。非表示でもスパイク検出を続け、フレームを固定している間は派生表示を固定する。
/// @see Docs/design/profiler.md 履歴と CPU/GPU の対応契約。
void TickProfilerWidgets(EditorContext& ctx);
/// @brief 診断表示の UI 状態を作る。EditorApp が所有し、EditorContext::profilerView へ渡す。
[[nodiscard]] std::shared_ptr<ProfilerViewState> CreateProfilerViewState();
/// @note プロジェクト切り替え・終了時に表示状態と派生行を捨てる。
void ResetProfilerWidgets(ProfilerViewState& state);
/// @brief 次に Profiler を描くときに開くタブを指定する。パネルの表示は呼び出し側が行う。
/// @param[in,out] state Profiler の表示状態。
/// @param[in] tab 開くタブ。
void RequestProfilerTab(ProfilerViewState& state, ProfilerTab tab);
void RegisterProfilerViewOperators(OperatorRegistry& registry);
}
