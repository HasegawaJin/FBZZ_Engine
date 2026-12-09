/// @file    WorkspaceOperators.cpp
/// @brief   エディター設定とドッキング配置を直接APIへ公開する。
/// @author  Hasegawa Jin
/// @date    2026-11-04
#include "../Project/SettingsDocument.hpp"
#include <Editor/EditorApp.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Panels/IPanel.hpp>
#include <Editor/Project/EditorSettings.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_set>

namespace fbzz::editor {
namespace {
bool ValidSettings(const EditorSettings& s)
{
    const auto range = [](float value, float lo, float hi) {
        return std::isfinite(value) && value >= lo && value <= hi;
    };
    for (const auto& panel : s.assetBrowser.panels)
        if (!range(panel.iconSize, 56.0f, 132.0f) || !range(panel.treeWidth, 140.0f, 420.0f)
            || panel.viewMode < 0 || panel.viewMode > 1 || panel.sortMode < 0 || panel.sortMode > 3) {
            return false;
        }
    const auto& import = s.defaultImportOptions;
    return static_cast<int>(import.sourceDcc) >= 0 && static_cast<int>(import.sourceDcc) <= 2
        && static_cast<int>(import.upAxis) >= 0 && static_cast<int>(import.upAxis) <= 2
        && static_cast<int>(import.normalMapConvention) >= 0 && static_cast<int>(import.normalMapConvention) <= 1
        && static_cast<int>(import.defaultCompression) >= 0 && static_cast<int>(import.defaultCompression) <= 7
        && range(s.ui.scale, 0.7f, 2.0f) && (s.ui.language == "en" || s.ui.language == "ja")
        && range(s.camera.speed, 0.001f, 10000.0f) && range(s.camera.sensitivity, 0.001f, 100.0f)
        && range(s.camera.orthoHeight, 0.01f, 100000.0f) && range(s.sceneView.gridSize, 0.001f, 10000.0f)
        && range(s.snap.pos, 0.001f, 10000.0f) && range(s.snap.rot, 0.001f, 360.0f)
        && range(s.snap.scale, 0.001f, 10000.0f) && s.gizmo.mode >= 0 && s.gizmo.mode <= 2
        && s.gizmo.space >= 0 && s.gizmo.space <= 1 && s.gizmo.pivot >= 0 && s.gizmo.pivot <= 1
        && s.gameView.aspect >= 0 && s.gameView.aspect <= static_cast<int>(EditorContext::GameViewportAspect::iPhoneLandscape)
        && s.gameView.playExecutionMode >= 0 && s.gameView.playExecutionMode <= static_cast<int>(PlayExecutionMode::STANDALONE)
        && s.gameView.playFocusMode >= 0 && s.gameView.playFocusMode <= static_cast<int>(EditorContext::PlayFocusMode::Unfocused)
        && s.mapMode.activeTool >= 0 && s.mapMode.activeTool <= static_cast<int>(EditorContext::MapTool::TerrainHole)
        && s.debugOverlay.navMeshDrawMode >= 0 && s.debugOverlay.navMeshDrawMode <= 4 && s.debugOverlay.viewMode >= 0 && s.debugOverlay.viewMode <= 3
        && range(s.debugOverlay.navMeshDrawDistance, 0.0f, 100000.0f)
        && s.autosave.intervalSec >= 10 && s.autosave.intervalSec <= 86400
        && range(s.terrainTool.brushRadius, 0.01f, 10000.0f) && range(s.terrainTool.brushStrength, 0.0f, 10000.0f)
        && s.terrainTool.brushFalloff >= 0 && s.terrainTool.brushFalloff <= 2
        && s.terrainTool.sculptMode >= 0 && s.terrainTool.sculptMode <= 8
        && s.animationPreview.labelMode >= 0 && s.animationPreview.labelMode <= 2
        && s.animationPreview.background >= 0 && s.animationPreview.background <= 3
        && range(s.animationPreview.ghostOffset, 0.0f, 0.5f)
        && range(s.animationPreview.cameraPitch, -1.35f, 1.35f)
        && range(s.animationPreview.speed, 0.05f, 4.0f) && range(s.animationPreview.fov, 12.0f, 90.0f)
        && range(s.console.detailRatio, 0.1f, 0.8f)
        && range(s.defaultImportOptions.unitScaleMultiplier, 0.000001f, 10000.0f);
}
} // namespace

void EditorApp::RegisterWorkspaceOperators()
{
    for (const char* action : {"inspect", "configure", "reload", "save"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "workspace.settings." + name;
        op.label = op.id;
        op.category = "Workspace";
        op.kind = name == "inspect" ? OpKind::Query : OpKind::Action;
        op.desc = "Directly queries/edits editor settings, hotkeys and panel settings. settings is a partial object of inspect. Arrays are replaced entirely. save writes the shared values and personal state to their normal destinations.";
        if (name == "configure") {
            OpParam patch;
            patch.name = "settings";
            patch.type = OpParamType::Data;
            op.params.push_back(std::move(patch));
        }
        op.poll = [](const OpContext& context, const OpArgs&) { return !context.ctx.projectRoot.empty(); };
        op.exec = [this, name](OpContext&, const OpArgs& args) {
            CaptureEditorSettingsFromContext();
            CaptureNormalPanelVisibility();
            if (name == "configure" || name == "reload") {
                EditorSettings after = m_settings;
                const std::string path = m_ctx.projectRoot + "/Assets/EditorConfig/editor_settings.toml";
                if (name == "reload") {
                    if (!after.Load(path, m_ctx.projectRoot)) {
                        return OpResult::Err("SETTINGS_READ_FAILED", "Cannot read the editor settings.");
                    }
                } else {
                    std::string text;
                    const OpData* patch = args.GetData("settings");
                    if (!patch || !settingsdocument::Patch(m_settings.ToToml(m_ctx.projectRoot), *patch, text)
                        || !after.LoadFromToml(text, m_ctx.projectRoot)
                        || !settingsdocument::Preserves(after.ToToml(m_ctx.projectRoot), *patch)) {
                        return OpResult::Err("BAD_ARG", "Unknown setting key, type mismatch or invalid value.");
                    }
                }
                if (!ValidSettings(after)) {
                    return OpResult::Err("BAD_ARG", "A setting value is out of range.");
                }
                std::unordered_set<std::string> names;
                for (const auto& binding : after.hotkeys.overrides) {
                    const auto& hotkeys = m_hotkeys.GetHotkeys();
                    const auto found = std::find_if(hotkeys.begin(), hotkeys.end(), [&binding](const auto& hotkey) {
                        return !hotkey.infoOnly && (hotkey.operatorId.empty() ? hotkey.name : hotkey.operatorId) == binding.name;
                    });
                    if (found == hotkeys.end() || !names.insert(binding.name).second
                        || (binding.key != ImGuiKey_None && (binding.key < ImGuiKey_NamedKey_BEGIN || binding.key >= ImGuiKey_NamedKey_END))) {
                        return OpResult::Err("BAD_ARG", "The hotkey name, duplicate or key code is invalid.");
                    }
                }
                for (const auto& [panel, open] : after.panelState.visibility) {
                    static_cast<void>(open);
                    if (!FindPanelByName(panel)) {
                        return OpResult::Err("UNKNOWN_PANEL", panel);
                    }
                }
                m_settings = std::move(after);
                ApplyEditorSettingsToContext(true);
                ImGuiIO& io = ImGui::GetIO();
                if (m_settings.ui.multiViewport) {
                    io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
                } else {
                    io.ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
                }
            }
            if (name == "save" && !m_settings.Save(m_ctx.projectRoot + "/Assets/EditorConfig/editor_settings.toml", m_ctx.projectRoot)) {
                return OpResult::Err("SETTINGS_SAVE_FAILED", "Cannot save the editor settings.");
            }
            OpData data = OpData::MakeObject();
            data.Set("settings", settingsdocument::Inspect(m_settings.ToToml(m_ctx.projectRoot)));
            data.Set("sharedPath", OpData(m_ctx.projectRoot + "/Assets/EditorConfig/editor_settings.toml"));
            data.Set("localPath", OpData(m_ctx.projectRoot + "/Library/EditorLocalState.toml"));
            return OpResult::Data(std::move(data));
        };
        m_operators.Register(std::move(op));
    }
    for (const char* action : {"inspect", "configure", "save"}) {
        EditorOperator op;
        const std::string name = action;
        op.id = "workspace.layout." + name;
        op.label = op.id;
        op.category = "Workspace";
        op.kind = name == "inspect" ? OpKind::Query : OpKind::Action;
        op.desc = "Directly gets/applies/saves the INI text of the docking layout. configure takes ini from inspect.";
        if (name == "configure") {
            OpParam ini;
            ini.name = "ini";
            ini.type = OpParamType::String;
            op.params.push_back(std::move(ini));
        }
        op.poll = [this](const OpContext&, const OpArgs&) { return !m_project->ImGuiIniPath().empty() && !m_ctx.mapEditingMode && !m_playMode.IsViewportLayoutActive(); };
        op.exec = [this, name](OpContext&, const OpArgs& args) {
            if (name == "configure") {
                const std::string ini = args.GetString("ini");
                if (ini.size() > 1024 * 1024 || ini.find('\0') != std::string::npos) {
                    return OpResult::Err("BAD_ARG", "The layout data is invalid.");
                }
                ImGui::LoadIniSettingsFromMemory(ini.c_str(), ini.size());
            }
            if (name == "save") {
                ImGui::SaveIniSettingsToDisk(m_project->ImGuiIniPath().c_str());
            }
            std::size_t size = 0;
            const char* ini = ImGui::SaveIniSettingsToMemory(&size);
            OpData data = OpData::MakeObject();
            data.Set("ini", OpData(std::string(ini, size)));
            data.Set("path", OpData(m_project->ImGuiIniPath()));
            return OpResult::Data(std::move(data));
        };
        m_operators.Register(std::move(op));
    }
}
} // namespace fbzz::editor
