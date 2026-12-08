/// @file    PlayModeController_Layout.cpp
/// @brief   Play 中の Game View 最大化レイアウトへの出入りと、パネル表示・ImGui 配置の退避と復元を扱う。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <imgui.h>
#include <imgui_internal.h>

namespace fbzz::editor {

void PlayModeController::UpdateViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels, IPanel* gameViewport)
{
    const bool shouldExpandGameView = Ctx().gameViewportLayout == EditorContext::GameViewportLayout::MAXIMIZED
        || (Ctx().gameViewportLayout == EditorContext::GameViewportLayout::AUTOMATIC && m_allowsPhysicalInput
        && Ctx().playFocusMode == EditorContext::PlayFocusMode::Maximized
        && !IsInEditor()
        && !HasPendingRestore());
    if (shouldExpandGameView && !m_viewportLayoutActive) {
        EnterViewportLayout(dockId, panels, gameViewport);
    } else if (!shouldExpandGameView && m_viewportLayoutActive) {
        ExitViewportLayout(dockId, panels);
    }
}

void PlayModeController::EnterViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels, IPanel* gameViewport)
{
    if (m_viewportLayoutActive) {
        return;
    }

    size_t iniSize = 0;
    const char* iniData = ImGui::SaveIniSettingsToMemory(&iniSize);
    m_layoutIni.assign(iniData, iniSize);

    m_layoutPanelVisibility.clear();
    m_layoutPanelVisibility.reserve(panels.size());
    for (const auto& panel : panels) {
        m_layoutPanelVisibility.push_back(panel->visible);
    }

    // Unity の Maximize On Play に近い挙動として、Play 中だけ Game View を中央 Dock
    // 全体へ広げる。Stop 時に保存済みレイアウトを復元し、ユーザーの通常レイアウトは変更しない。
    m_viewportLayoutActive = true;
    Ctx().gameViewportMaximized = true;
    m_layoutIniFilename = ImGui::GetIO().IniFilename;
    ImGui::GetIO().IniFilename = nullptr;

    for (auto& panel : panels) {
        panel->visible = (panel.get() == gameViewport);
    }

    if (gameViewport) {
        gameViewport->visible = true;
    }
    if (m_allowsPhysicalInput && Ctx().gameViewportLayout == EditorContext::GameViewportLayout::AUTOMATIC) {
        Ctx().requests.Post(request::FocusGameViewport{});
    }

    BuildViewportLayout(dockId);
}

void PlayModeController::ExitViewportLayout(uint32_t dockId, std::vector<std::unique_ptr<IPanel>>& panels)
{
    if (!m_viewportLayoutActive) {
        return;
    }

    m_viewportLayoutActive = false;
    Ctx().gameViewportMaximized = false;
    ImGui::GetIO().IniFilename = m_layoutIniFilename;

    if (m_layoutPanelVisibility.size() == panels.size()) {
        for (size_t index = 0; index < panels.size(); ++index) {
            panels[index]->visible = m_layoutPanelVisibility[index];
        }
    }

    ImGui::DockBuilderRemoveNode(static_cast<ImGuiID>(dockId));
    if (!m_layoutIni.empty()) {
        ImGui::ClearIniSettings();
        ImGui::LoadIniSettingsFromMemory(
            m_layoutIni.data(), m_layoutIni.size());
    }
}

void PlayModeController::BuildViewportLayout(uint32_t dockId)
{
    const ImGuiID root = static_cast<ImGuiID>(dockId);
    ImGui::DockBuilderRemoveNode(root);
    ImGui::DockBuilderAddNode(
        root, ImGuiDockNodeFlags_DockSpace | ImGuiDockNodeFlags_PassthruCentralNode);
    ImGui::DockBuilderSetNodeSize(root, ImGui::GetMainViewport()->WorkSize);
    ImGui::DockBuilderDockWindow("Game", root);
    ImGui::DockBuilderFinish(root);
}

} // namespace fbzz::editor
