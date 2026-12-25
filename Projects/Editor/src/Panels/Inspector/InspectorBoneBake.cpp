/// @file    InspectorBoneBake.cpp
/// @brief   明示的な再生モードと、安全な CPU ボーン消費側の既定値。
/// @author  Hasegawa Jin
/// @date    2026-10-12
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Editor/UI/Localization.hpp>
#include "InspectorBoneBake.hpp"
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <imgui.h>
namespace fbzz::editor {
void DrawBoneBakeControls(scene::AnimatorComponent& animator)
{
    const char* playbackModes[] = {"Standard", "Baked CPU", "Shared GPU (CPU compatible)", "Shared GPU pose"};
    property::Combo("Animation playback", &animator.boneBakeMode, playbackModes, 4);
    if (animator.boneBakeMode == static_cast<int>(scene::BoneBakeMode::LEGACY)) {
        return;
    }
    property::DragFloat("Bake frequency (Hz)", &animator.boneBakeSampleRate, 1.0f, 1.0f, 1000.0f);
    property::DragFloat("Full detail distance (m)", &animator.boneBakeMinDistance, 0.5f, 0.0f, 10000.0f);
    property::Checkbox("CPU bone transforms required", &animator.boneBakeRequireCpuBones);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("Keep enabled when scripts, sockets or other components read bone transforms."));
    }
    ImGui::TextDisabled(LOCT("Playback: %s"), scene::BoneBakeFallbackName(animator.boneBake.fallback));
}
}
