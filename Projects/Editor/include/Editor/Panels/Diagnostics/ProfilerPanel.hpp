/// @file    ProfilerPanel.hpp
/// @brief   CPU・GPU・スクリプト・メモリ・描画統計を 1 つの画面で見る Profiler。
/// @author  Hasegawa Jin
/// @date    2026-10-03
#pragma once
#include <Editor/Panels/IPanel.hpp>
#include <memory>

namespace fbzz::editor {
struct ProfilerViewState;

/// @brief どのタブでも同じフレームを見る Profiler。
/// @note 窓の識別子は旧名の `Analysis` のまま変えない。保存済みのドッキング配置と表示状態を引き継ぐため。
class ProfilerPanel final : public IPanel {
public:
    /// @brief 表示状態を受け取って作る。
    /// @param[in] view EditorApp が持つ表示状態。設定の読み書きに使う。
    explicit ProfilerPanel(std::shared_ptr<ProfilerViewState> view);

    const char* GetWindowName() const override { return "Analysis"; }
    const char* GetWindowTitle() const override { return "Profiler"; }
    const char* GetViewMenuName() const override { return "Profiler"; }
    bool GetDefaultVisibility() const override { return false; }
    void OnLoadSettings(const EditorSettings& settings) override;
    void OnSaveSettings(EditorSettings& settings) const override;

protected:
    void OnRenderContent(EditorContext& ctx) override;

private:
    std::shared_ptr<ProfilerViewState> m_view; ///< 表示状態。EditorContext::profilerView と同じ実体。
};
} // namespace fbzz::editor
