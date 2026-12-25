/// @file    ScriptRequirementsPanel.cpp
/// @brief   必須設定の問題一覧から選択・再検証する UI。
/// @author  Hasegawa Jin
/// @date    2026-09-29
#include <Editor/Panels/Project/ScriptRequirementsPanel.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/OperatorFeedback.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>

namespace fbzz::editor {
void ScriptRequirementsPanel::OnBeforeBegin(EditorContext& ctx)
{
    ImGui::SetNextWindowSize({720, 420}, ImGuiCond_FirstUseEver);
    if (ctx.scriptRequirementReview.focusPanel) {
        ImGui::SetNextWindowFocus();
        ImGui::SetNextWindowCollapsed(false);
        ctx.scriptRequirementReview.focusPanel = false;
    }
}

void ScriptRequirementsPanel::OnRenderContent(EditorContext& ctx)
{
    auto& review = ctx.scriptRequirementReview;
    const bool available = CanInvokeOperator(ctx, "script.requirements.validate");
    ImGui::BeginDisabled(!available);
    if (ImGui::Button(review.checked ? LOC("Re-validate") : LOC("Check required settings"))) {
        OpArgs args;
        args.Set("showPanel", false);
        RunOperator(ctx, "script.requirements.validate", args);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(LOCT("Re-validate after making changes"));
    if (!available) {
        widgets::TextWrapped(LOCT("Open the scene in edit mode; validation is possible after Script loading completes."));
    }
    if (!review.message.empty()) {
        widgets::TextWrapped("%s", loc::RuntimeText(review.message.c_str()));
    }
    if (!IsScriptRequirementReviewCurrent(ctx)) {
        widgets::TextWrapped(LOCT("There is no validation result for this scene. Run the check."));
        return;
    }
    ImGui::Separator();
    ImGui::Text(LOCT("As of validation: %d Script(s) / %zu problem(s)"), review.scriptsChecked, review.rows.size());
    if (review.unavailableScripts) {
        widgets::TextWrapped(LOCT("%d Script(s) are not loaded, so validation is incomplete. Re-validate after building and loading."), review.unavailableScripts);
    } else if (review.rows.empty()) {
        ImGui::TextColored({0.35f, 0.85f, 0.5f, 1}, LOCT("No required settings are missing as of validation."));
    }
    widgets::TextWrapped(LOCT("Clicking an item moves to the Inspector. References set in Awake are re-evaluated during Play."));
    if (ImGui::BeginTable("requirements", 4, ImGuiTableFlags_BordersInnerH |
        ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn(LOC("Target"));
        ImGui::TableSetupColumn(LOC("Script"));
        ImGui::TableSetupColumn(LOC("Item"));
        ImGui::TableSetupColumn(LOC("Reason"));
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < review.rows.size(); ++i) {
            const auto& row = review.rows[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!available);
            if (ImGui::Selectable((row.issue.objectName + "###issue").c_str(),
                false, ImGuiSelectableFlags_SpanAllColumns)) {
                OpArgs args;
                args.Set("index", static_cast<int>(i));
                args.Set("revision", review.revision);
                const auto result = InvokeOperator(ctx, "script.requirements.reveal", args);
                review.message = result.ok ? std::string{} : OperatorFailureReason(result);
            }
            ImGui::EndDisabled();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.issue.scriptType.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(row.issue.fieldKey.empty() ? row.issue.componentDisplay.c_str() : row.issue.fieldKey.c_str());
            ImGui::TableNextColumn();
            widgets::TextWrapped("%s", scene::FormatScriptRequirementIssue(row.issue).c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}
} // namespace fbzz::editor
