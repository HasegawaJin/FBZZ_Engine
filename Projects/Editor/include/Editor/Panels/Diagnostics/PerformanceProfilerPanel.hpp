/// @file    PerformanceProfilerPanel.hpp
/// @brief   CPU と Rendering を表示する Performance Profiler。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <Editor/Panels/IPanel.hpp>
#include <Core/Profiler/Profiler.hpp>
namespace fbzz::editor {
/// CPU 収集範囲の入力欄。パネルを作り直すと実効中のフィルターから再同期する。
struct PerformanceCollectionControlsState {
    char category[129] = {};                         ///< 収集する category の入力バッファ。
    char scope[257] = {};                            ///< 収集する scope 部分文字列の入力バッファ。
    profiler::PerformanceCaptureFilter observed;     ///< 入力欄へ最後に反映した要求済みフィルター。
};
/// 同一条件ベンチマーク開始フォームの入力値。
struct PerformanceBenchmarkControlsState {
    char label[257] = "capture";    ///< キャプチャ名。
    char scenario[257] = {};        ///< シーンとワークロードの説明。
    char camera[257] = {};          ///< 固定カメラの説明。
    char configuration[1025] = {};  ///< dt・seed・品質などの固定条件。
    int warmupFrames = 120;         ///< 計測前のウォームアップフレーム数。
    int sampleFrames = 600;         ///< 計測フレーム数。
};
class PerformanceProfilerPanel final : public IPanel {
public:
    const char* GetWindowName() const override { return "Analysis"; }
    const char* GetWindowTitle() const override { return "Performance Profiler"; }
    const char* GetViewMenuName() const override { return "Performance Profiler"; }
    bool GetDefaultVisibility() const override { return false; }
    void OnLoadSettings(const EditorSettings& settings) override;
    void OnSaveSettings(EditorSettings& settings) const override;
protected:
    void OnRenderContent(EditorContext& ctx) override;
private:
    PerformanceCollectionControlsState m_collection;  ///< CPU 収集範囲フォームの状態。
    PerformanceBenchmarkControlsState m_benchmark;    ///< ベンチマークフォームの状態。
};
}
