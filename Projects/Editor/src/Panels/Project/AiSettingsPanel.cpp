/// @file    AiSettingsPanel.cpp
/// @brief   AI 連携の状態表示とセットアップ操作を描画する。
/// @author  Hasegawa Jin
/// @date    2026-08-12
#include <Editor/Panels/Project/AiSettingsPanel.hpp>

#include <Editor/Ai/Bus/NamedPipeServer.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Op/EditorOperator.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Localization.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>

#include <imgui.h>

#include <array>
#include <cfloat>
#include <utility>

namespace fbzz::editor {

namespace {

constexpr float INITIAL_WIDTH_IN_FONT_UNITS = 33.0f;
constexpr float INITIAL_HEIGHT_IN_FONT_UNITS = 27.0f;

struct PermissionOption {
    const char* value; ///< クライアント設定に保存する識別子。
    const char* label; ///< パネルの権限選択に表示する名前。
    const char* description; ///< 選択した権限で可能な操作の説明。
};

constexpr std::array<PermissionOption, 3> PERMISSIONS = {{
    {"read", "Read only", "Inspect scenes, logs, and captures."},
    {"dry-run", "Dry run", "Preview changes and validate arguments."},
    {"write", "Write", "Apply edits, save files, and start playtests."},
}};

/// @brief 選択した権限の識別子を返し、その権限でできる操作を表示する。
const char* DrawPermissionSelector(int& selection)
{
    ImGui::TextUnformatted(LOCT("Client permission"));
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##ClientPermission", LOCT(PERMISSIONS[selection].label))) {
        for (int index = 0; index < static_cast<int>(PERMISSIONS.size()); ++index) {
            if (ImGui::Selectable(LOC(PERMISSIONS[index].label), index == selection)) {
                selection = index;
            }
        }
        ImGui::EndCombo();
    }
    const auto& permission = PERMISSIONS[selection];
    widgets::TextWrapped("%s", LOCT(permission.description));
    return permission.value;
}

/// @brief 診断の対象名と結果を並べ、配色とテキストの両方で状態を伝える。
void DrawStatus(const char* label, const char* status, ThemeColor color)
{
    ImGui::TextUnformatted(LOCT(label));
    ImGui::SameLine();
    ImGui::TextColored(EditorTheme::Color(color), "%s", LOCT(status));
}

} // namespace

void AiSettingsPanel::OnBeforeBegin(EditorContext&)
{
    const float fontSize = ImGui::GetFontSize();
    ImGui::SetNextWindowSize({fontSize * INITIAL_WIDTH_IN_FONT_UNITS, fontSize * INITIAL_HEIGHT_IN_FONT_UNITS},
                             ImGuiCond_FirstUseEver);
}

void AiSettingsPanel::RefreshDiagnostics(const EditorContext& ctx)
{
    m_status = ai::AiSetupService::Inspect(ctx.engineRoot);
    m_inspectedEngineRoot = ctx.engineRoot;

    // 診断の更新で編集中の選択を戻さない。既存の登録権限は初回だけ読み込む。
    if (!m_hasDiagnostics) {
        for (int index = 0; index < static_cast<int>(PERMISSIONS.size()); ++index) {
            if (m_status.desktopPermission == PERMISSIONS[index].value) {
                m_desktopPermission = index;
                break;
            }
        }
    }
    m_hasDiagnostics = true;
}

void AiSettingsPanel::SetMessage(std::string message, bool error)
{
    m_message = std::move(message);
    m_messageIsError = error;
}

void AiSettingsPanel::OnRenderContent(EditorContext& ctx)
{
    if (!m_hasDiagnostics || m_inspectedEngineRoot != ctx.engineRoot) {
        RefreshDiagnostics(ctx);
    }

    DrawConnection(ctx);
    ImGui::Spacing();
    ImGui::SeparatorText(LOC("Client setup"));
    if (!m_status.nodeFound) {
        widgets::TextWrapped("%s", LOCT("Install Node.js 24.10 or later and add it to PATH."));
    }
    if (!m_status.mcpDistFound) {
        widgets::TextWrapped("%s", LOCT("Build Projects/EditorMcp with npm run build."));
    }

    if (ImGui::BeginTabBar("AIClients")) {
        if (ImGui::BeginTabItem("Codex")) {
            DrawCodexSetup();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Claude Code")) {
            DrawClaudeCodeSetup();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Claude Desktop")) {
            DrawClaudeDesktopSetup(ctx);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    if (!m_message.empty()) {
        const ThemeColor color = m_messageIsError ? ThemeColor::Danger : ThemeColor::Info;
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(color));
        widgets::TextWrapped("%s", m_message.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::Spacing();
    DrawDiagnostics(ctx);
}

void AiSettingsPanel::DrawConnection(EditorContext& ctx)
{
    ImGui::SeparatorText(LOC("Editor connection"));
    if (ctx.aiCommandBusRunning) {
        DrawStatus("Editor Command Bus", "Listening", ThemeColor::Success);
    } else if (ctx.aiCommandBusEnabled) {
        DrawStatus("Editor Command Bus", "Listener failed to start", ThemeColor::Danger);
    } else {
        DrawStatus("Editor Command Bus", "Listener stopped", ThemeColor::TextMuted);
    }

    bool enabled = ctx.aiCommandBusEnabled;
    ImGui::BeginDisabled(!CanInvokeOperator(ctx, "ai.command_bus"));
    if (ImGui::Checkbox(LOC("Enable Editor Command Bus"), &enabled)) {
        SetCommandBusEnabled(ctx, enabled);
    }
    ImGui::SetItemTooltip("%s", LOCT("Controls the listener now and on the next Editor launch."));
    if (ctx.aiCommandBusEnabled && !ctx.aiCommandBusRunning) {
        if (ImGui::Button(LOC("Retry listener"))) {
            SetCommandBusEnabled(ctx, true);
        }
    }
    ImGui::EndDisabled();

    widgets::TextWrapped("%s", ai::DEFAULT_EDITOR_COMMAND_BUS_PIPE);
    if (ImGui::SmallButton(LOC("Copy pipe name"))) {
        ImGui::SetClipboardText(ai::DEFAULT_EDITOR_COMMAND_BUS_PIPE);
        SetMessage(LOCT("Pipe name copied."), false);
    }
}

void AiSettingsPanel::SetCommandBusEnabled(EditorContext& ctx, bool enabled)
{
    OpArgs args;
    args.Set("enabled", enabled);
    const auto result = InvokeOperator(ctx, "ai.command_bus", args);
    if (!result.ok) {
        SetMessage(LOCT("Could not start the listener. Check the Console."), true);
        return;
    }
    SetMessage(LOCT(enabled ? "Editor listener started." : "Editor listener disabled."), false);
}

void AiSettingsPanel::DrawCodexSetup()
{
    const char* permission = DrawPermissionSelector(m_codexPermission);
    widgets::TextWrapped("%s", LOCT("Paste into .codex/config.toml, updating the fbzz_editor entry if it exists. Open a new Codex session to connect."));
    ImGui::BeginDisabled(!m_status.mcpDistFound);
    if (ImGui::Button(LOC("Copy Codex MCP settings"))) {
        const auto config = ai::AiSetupService::BuildCodexMcpConfig(m_status.mcpStdioPath, permission);
        ImGui::SetClipboardText(config.c_str());
        SetMessage(LOCT("Codex MCP settings copied."), false);
    }
    ImGui::EndDisabled();
}

void AiSettingsPanel::DrawClaudeCodeSetup()
{
    const char* permission = DrawPermissionSelector(m_claudeCodePermission);
    widgets::TextWrapped("%s", LOCT("Run the copied registration command in your project's terminal."));
    ImGui::BeginDisabled(!m_status.mcpDistFound);
    if (ImGui::Button(LOC("Copy Claude Code command"))) {
        const auto command = ai::AiSetupService::BuildClaudeCodeCommand(m_status.mcpStdioPath, permission);
        ImGui::SetClipboardText(command.c_str());
        SetMessage(LOCT("Claude Code command copied."), false);
    }
    ImGui::EndDisabled();
}

void AiSettingsPanel::DrawClaudeDesktopSetup(const EditorContext& ctx)
{
    if (m_status.desktopConfigBroken) {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Danger));
        widgets::TextWrapped("%s", LOCT("Fix claude_desktop_config.json before registering."));
        ImGui::PopStyleColor();
    } else {
        DrawStatus("Claude Desktop", m_status.desktopRegistered ? "MCP registered" : "MCP not registered",
                   m_status.desktopRegistered ? ThemeColor::Success : ThemeColor::TextMuted);
    }

    const char* permission = DrawPermissionSelector(m_desktopPermission);
    const bool canRegister = m_status.nodeFound && m_status.mcpDistFound && !m_status.desktopConfigBroken;
    ImGui::BeginDisabled(!canRegister);
    if (ImGui::Button(LOC(m_status.desktopRegistered ? "Update Claude Desktop" : "Register Claude Desktop"))) {
        std::string error;
        if (ai::AiSetupService::RegisterClaudeDesktop(m_status.mcpStdioPath, permission, error)) {
            RefreshDiagnostics(ctx);
            SetMessage(LOCT("Claude Desktop settings saved. Restart Claude Desktop to apply them."), false);
        } else {
            SetMessage(std::move(error), true);
        }
    }
    ImGui::EndDisabled();

    if (!ImGui::Button(LOC("Launch Claude Desktop"))) {
        return;
    }

    std::string error;
    if (!ai::AiSetupService::LaunchClaudeDesktop(error)) {
        SetMessage(std::move(error), true);
        return;
    }
    SetMessage(LOCT("Claude Desktop launch requested."), false);
}

void AiSettingsPanel::DrawDiagnostics(const EditorContext& ctx)
{
    if (!ImGui::CollapsingHeader(LOC("Diagnostics"))) {
        return;
    }

    if (ImGui::Button(LOC("Refresh"))) {
        RefreshDiagnostics(ctx);
        SetMessage(LOCT("Diagnostics updated."), false);
    }
    DrawStatus("Node.js", m_status.nodeFound ? "Found on PATH" : "Missing from PATH",
               m_status.nodeFound ? ThemeColor::Success : ThemeColor::Warning);
    DrawStatus("Editor MCP", m_status.mcpDistFound ? "Entry point found" : "Entry point missing",
               m_status.mcpDistFound ? ThemeColor::Success : ThemeColor::Warning);
    if (!ctx.projectRoot.empty()) {
        ImGui::TextDisabled("%s", LOCT("Project root"));
        widgets::TextWrapped("%s", ctx.projectRoot.c_str());
    }
    if (m_status.mcpDistFound) {
        ImGui::TextDisabled("%s", LOCT("MCP entry point"));
        widgets::TextWrapped("%s", m_status.mcpStdioPath.c_str());
    }
}

} // namespace fbzz::editor
