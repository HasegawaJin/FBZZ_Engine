/// @file    InspectorAvatarMaskSections.cpp
/// @brief   Avatar Mask Inspector の設定・プリセット・Advanced Rules など、UI セクションごとの描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorAvatarMaskEditor.hpp"
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "../../Material/MaterialAuthoringEditing.hpp"
#include <optional>
#include <Editor/Panels/Inspector/AssetInspectorState.hpp>
#include <Editor/Panels/Inspector/InspectorPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationMaskPreview.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Panels/Preview/CurveAssetPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreview.hpp>
#include <Editor/Panels/Preview/MaterialPreviewCore.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/Import/Settings/ImportSettingsSchema.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/Fluid/Authoring/FluidInspector.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/Material/MaterialInspectorWidgets.hpp>
#include <Editor/VFX/ParticleMaterialInspector.hpp>
#include <Editor/Inspector/Widgets/PostProcessInspectorWidgets.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/VFX/VfxAssetSummary.hpp>
#include <Editor/Inspector/ImGuiReflector.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Audio/AudioManager.hpp>
#include <Engine/Audio/Synthesis/Synth.hpp>
#include <Engine/Application.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/UI/Localization.hpp>
#include <Tools/TerrainPaintLibrary.hpp>
#include <Engine/Asset/Terrain/FzTerrainSerializer.hpp>
#include <Engine/Scene/Terrain/TerrainAssetSerializer.hpp>
#include <Engine/Asset/Material/MaterialAsset.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Engine/Asset/Model/ModelAsset.hpp>
#include <Engine/Asset/VFX/Curves/ParticleCurveAsset.hpp>
#include <Engine/Asset/Physics/PhysicsMaterialAsset.hpp>
#include <Engine/Asset/Fluid/Import/VectorFieldFile.hpp>
#include <Engine/Asset/RenderSettings/PostProcessProfile.hpp>
#include <Engine/Asset/Audio/SynthAsset.hpp>
#include <Engine/Asset/Terrain/TerrainAsset.hpp>
#include <Engine/Asset/Texture/TexDescSerializer.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <Graphics/RHI/Resources/Textures/ITexture.hpp>
#include <Graphics/RHI/Resources/ResourceManager.hpp>
#include <Engine/Scene/Components/Geometry/MaterialComponent.hpp>
#include <Engine/Scene/Components/Terrain/TerrainComponent.hpp>
#include <Engine/Scene/Components/Water/WaterComponent.hpp>
#include <Engine/Scene/Scene.hpp>
#include <Core/Util/StringUtils.hpp>
#include <Engine/Util/Types/Uuid.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace fbzz::editor::inspector_mask {

void AvatarMaskEditor::DrawDefaultInclude()
{
    ImGui::SeparatorText(LOC("Mask"));
    // defaultInclude を切り替えると「列挙したボーンだけ有効」と「列挙したボーンだけ無効」が
    // 反転する。上半身マスクは前者、指だけ抜くマスクは後者が書きやすい。
    if (property::Checkbox(LOC("Default Include (also enables unlisted bones)"), &m_mask.defaultInclude)) {
        m_dirty = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            LOCT("OFF: bones not in the list below get weight 0 (use for upper body only, etc.)\n"
                 "ON : bones not in the list below get weight 1 (use to exclude only the fingers, etc.)"));
    }
}

void AvatarMaskEditor::DrawSkeletonSource()
{
    // Humanoid プリセット
    // FBX を指定すると同じスケルトンをツリーで編集できる。AssetPathField は
    // ピッカー・拡張子検証・Asset Browser からの D&D を共通で提供する。
    ImGui::SeparatorText(LOC("Skeleton Source"));
    if (property::AssetPathField("Skeleton Source", m_mask.skeletonSourcePath,
                                 ".fbx,.obj,.gltf,.glb", m_ctx.projectRoot)) {
        m_mask.skeletonSourceSignature.clear();
        m_dirty = true;
    }
    if (m_sourceChanged) {
        widgets::NoteText(LOCT("The source FBX has changed. Check the bone structure and mask rules."), EditorTheme::Color(ThemeColor::Warning));
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Accept Current FBX"))) {
            m_mask.skeletonSourceSignature = m_currentSourceSignature;
            m_dirty = true;
        }
    } else if (m_sourceSignatureMissing && !m_mask.skeletonSourcePath.empty()) {
        widgets::NoteText(LOCT("The reference for FBX change detection is not saved. Apply sets the current FBX as the reference."));
    }

    widgets::NoteText(LOCT("Specifying an FBX shows the hierarchy tree. Drag bones from the tree to add them to a range."));
}

void AvatarMaskEditor::DrawPresetButtons()
{
    ImGui::SeparatorText(LOC("Presets"));
    constexpr const char* kPresets[] = {
        "Upper Body", "Lower Body", "Arms Only", "Hands Only", "Facial", "Root Motion Only" };
    for (int i = 0; i < static_cast<int>(std::size(kPresets)); ++i) {
        if (i > 0) {
            ImGui::SameLine();
        }
        if (ImGui::Button(LOC(kPresets[i]))) {
            ReplaceWithPreset(kPresets[i]);
        }
    }
}

void AvatarMaskEditor::DrawSavedPresets()
{
    ImGui::SeparatorText(LOC("Saved Presets"));
    property::AssetPathField("Preset File", m_state.presetPath,
                            ".maskpreset,.mask", m_ctx.projectRoot);
    ImGui::SameLine();
    if (ImGui::Button(LOC("Load Preset")) && !m_state.presetPath.empty()) {
        asset::AvatarMaskAsset loadedPreset;
        const std::string presetLoadPath = asset::AssetManager::ResolveAssetPath(m_state.presetPath);
        if (asset::LoadAvatarMaskAsset(
                presetLoadPath.empty() ? m_state.presetPath : presetLoadPath, loadedPreset)) {
            const std::string currentSource = m_mask.skeletonSourcePath;
            const std::string currentSignature = m_currentSourceSignature;
            m_mask = std::move(loadedPreset);
            if (!currentSource.empty()) {
                m_mask.skeletonSourcePath = currentSource;
                m_mask.skeletonSourceSignature = currentSignature;
            }
            m_state.presetMessage = LOCT("Preset loaded");
            m_dirty = true;
        } else {
            m_state.presetMessage = LOCT("Preset load failed");
        }
    }
    if (!m_state.presetMessage.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", m_state.presetMessage.c_str());
    }
}

void AvatarMaskEditor::DrawBodyParts()
{
    ImGui::SeparatorText(LOC("Body Parts"));
    for (int p = 0; p < static_cast<int>(asset::HumanoidBodyPart::Count); ++p) {
        const auto part = static_cast<asset::HumanoidBodyPart>(p);
        ImGui::PushID(p);
        if (ImGui::SmallButton("+")) {
            AddBodyPartRules(part);
            asset::CompressAvatarMaskEntries(m_mask);
            m_dirty = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("-")) {
            const auto& patterns = asset::HumanoidBonePatterns(part);
            SetRule(patterns.empty() ? asset::HumanoidBodyPartName(part) : patterns.front(),
                    MaskRuleState::Exclude, 0.0f);
            m_dirty = true;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(asset::HumanoidBodyPartName(part));
        ImGui::PopID();
        if (p % 2 == 0 && p + 1 < static_cast<int>(asset::HumanoidBodyPart::Count)) {
            ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.5f);
        }
    }
}

void AvatarMaskEditor::DrawQuickActions()
{
    ImGui::Spacing();
    if (ImGui::Button(LOC("Mirror Left / Right"))) {
        MirrorMask();
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("All Include"))) {
        m_mask.defaultInclude = true;
        m_dirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("All Exclude"))) {
        m_mask.defaultInclude = false;
        m_mask.entries.clear();
        m_dirty = true;
    }
}

void AvatarMaskEditor::DrawAdvancedRules()
{
    ImGui::SeparatorText(LOC("Advanced Rules"));
    int removeEntry = -1;
    if (ImGui::BeginTable("##mask_advanced_rules", 6,
                          ImGuiTableFlags_BordersInnerV |
                          ImGuiTableFlags_SizingStretchProp |
                          ImGuiTableFlags_NoSavedSettings |
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY,
                          { 0.0f, ImGui::GetFrameHeightWithSpacing() * 9.0f },
                          std::max(ImGui::GetContentRegionAvail().x, 454.0f + ImGui::GetFontSize() * 12.0f))) {
        ImGui::TableSetupColumn("Bone", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(LOC("Weight"), ImGuiTableColumnFlags_WidthFixed, 104.0f);
        ImGui::TableSetupColumn(LOC("Depth"), ImGuiTableColumnFlags_WidthFixed, 94.0f);
        ImGui::TableSetupColumn(LOC("Ramp"), ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn(LOC("Children"), ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, 28.0f);
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(m_mask.entries.size()); ++i) {
            auto& entry = m_mask.entries[static_cast<size_t>(i)];
            ImGui::PushID(i);
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            char boneBuffer[256];
            std::snprintf(boneBuffer, sizeof(boneBuffer), "%s", entry.bonePath.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##bone", boneBuffer, sizeof(boneBuffer))) {
                entry.bonePath = boneBuffer;
                m_dirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(LOCT("Bone name (\"Spine1\") or path (\"Hips/Spine/Spine1\")"));
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderFloat("##w", &entry.weight, 0.0f, 1.0f, "w %.2f")) {
                m_dirty = true;
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragInt("##depth", &entry.blendDepth, 0.1f, 0, 8, "depth %d")) {
                m_dirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(
                    LOCT("At 0, it is uniform over the descendants. At 1 or more, weight ramps up gradually downward from this bone,\n"
                         "preventing the pose from breaking at the upper/lower body boundary.\n"
                         "The ramp starts at \"the specified bone itself\", so the higher the depth,\n"
                         "the less the starting bone reaches the weight (the Ramp column on the right is the effective value)."));
            }

            // ランプの実効値
            // RampedWeight = weight×(depth+1)/(blendDepth+1)。「Chest に weight 1.0 /
            // depth 2」は実効 0.33 になるが、この数字がどこにも出ていなかったため、
            // 編集した場所へそのまま出す。
            ImGui::TableNextColumn();
            {
                const std::vector<float> ramp =
                    maskaudit::BlendDepthRamp(entry.weight, entry.blendDepth);
                std::string rampText;
                for (std::size_t r = 0; r < ramp.size(); ++r) {
                    char value[16];
                    std::snprintf(value, sizeof(value), "%.2f", ramp[r]);
                    if (r > 0) {
                        rampText += " > ";
                    }
                    rampText += value;
                }
                const bool rootFallsShort =
                    !ramp.empty() && ramp.front() < entry.weight - 0.001f;
                ImGui::TextColored(rootFallsShort
                        ? EditorTheme::Color(ThemeColor::Warning)
                        : EditorTheme::Color(ThemeColor::TextMuted),
                    "%s", rampText.c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    if (rootFallsShort) {
                        ImGui::SetTooltip(
                            LOCT("The starting %s only takes effect up to %.2f "
                                 "(%.0f%% of the Base Layer remains).\n"
                                 "To make it take effect exactly as the weight says, set depth to 0."),
                            entry.bonePath.empty() ? LOCT("(bone)") : entry.bonePath.c_str(),
                            ramp.front(), (1.0f - ramp.front()) * 100.0f);
                    } else {
                        ImGui::SetTooltip(LOCT("Takes effect from the starting point in order with these effective weights."));
                    }
                }
            }

            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##children", &entry.includeChildren)) {
                m_dirty = true;
            }

            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) {
                removeEntry = i;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeEntry >= 0) {
        m_mask.entries.erase(m_mask.entries.begin() + removeEntry);
        m_dirty = true;
    }
    if (ImGui::Button(LOC("Add Bone Entry"))) {
        m_mask.entries.push_back(asset::AvatarMaskEntry{});
        m_dirty = true;
    }
}

} // namespace fbzz::editor::inspector_mask
