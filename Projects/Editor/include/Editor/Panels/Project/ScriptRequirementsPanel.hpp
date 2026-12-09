/// @file    ScriptRequirementsPanel.hpp
/// @brief   Script の必須設定を確認する一覧パネル。
/// @author  Hasegawa Jin
/// @date    2026-09-29
#pragma once
#include <Editor/Panels/IPanel.hpp>

namespace fbzz::editor {
class ScriptRequirementsPanel final : public IPanel {
public:
    const char* GetWindowName() const override { return "Script Requirements"; }
    const char* GetViewMenuName() const override { return "Required Settings Check"; }
    bool GetDefaultVisibility() const override { return false; }
protected:
    void OnBeforeBegin(EditorContext& ctx) override;
    void OnRenderContent(EditorContext& ctx) override;
};
} // namespace fbzz::editor
