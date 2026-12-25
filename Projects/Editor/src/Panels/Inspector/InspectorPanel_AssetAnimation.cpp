/// @file    InspectorPanel_AssetAnimation.cpp
/// @brief   .anim アセット用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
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
#include <Core/Util/FileIO.hpp>
#include <Core/Util/PathUtil.hpp>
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

namespace fbzz::editor {

void InspectorPanel::DrawAnimationAssetInspector(EditorContext& ctx, const std::string& absPath)
{
    // .anim バイナリ
    ImGui::TextDisabled("%s", LOCT("Type: Animation Clip"));
    ImGui::Spacing();

    const auto handle = asset::AssetManager::Load<asset::AnimationClip>(absPath);
    if (!handle.IsValid()) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Load failed"));
    } else if (const auto* clip = asset::AssetManager::Get(handle)) {
        ImGui::SeparatorText(LOC("Info"));
        property::LabelText("Name",         "%s",    clip->name.c_str());
        property::LabelText("Duration",     "%.3f s", clip->GetDurationSeconds());
        property::LabelText("FPS",          "%.1f",  clip->frameRate);
        property::LabelText("Tracks",       "%zu",   clip->tracks.size());
        // Loop Time は .anim へ焼かれた値。.anim は再インポートで上書きされる生成物のため
        // ここでは編集させず、原本の FBX 側で行う設定であることだけ明示する。
        property::LabelText("Loop Time", "%s", clip->loop ? "On" : "Off");
        widgets::NoteText(LOCT("Edit in the source FBX > Animation."));

        // Root Motion
        // "Yes / No" だけだと No のとき専用ノード不在か候補未検出かを切り分けられないため、
        // 解決済みノード名と自動検出の候補を並べて提示する。
        property::LabelText("Root Motion", "%s",
                         clip->hasRootMotion ? LOCT("Yes (clip defined)") : "No");
        if (clip->hasRootMotion) {
            property::LabelText("  Node", "%s",
                             clip->rootMotionNodeName.empty()
                                 ? "(unnamed)"
                                 : clip->rootMotionNodeName.c_str());
            property::LabelText("  Axes", "XZ:%s  Y:%s  Rot:%s",
                             clip->rootMotionApplyXZ ? "on" : "off",
                             clip->rootMotionApplyY ? "on" : "off",
                             clip->rootMotionApplyRotation ? "on" : "off");
        } else {
            const uint32_t candidate = asset::AutoDetectRootMotionTrackIndex(*clip);
            if (candidate < clip->tracks.size()) {
                property::LabelText("  Candidate", "%s",
                                 clip->tracks[candidate].nodeName.c_str());
                widgets::NoteText(LOCT("Available when the Animator's Root Motion Source is set to Auto Detect."));
            } else {
                widgets::NoteText(LOCT("No candidate node. Explicitly specify Node Name in the Animator."));
            }
        }

        // Events テーブル
        if (!clip->events.empty()) {
            ImGui::SeparatorText(LOC("Events"));
            if (ImGui::BeginTable("##anim_events", 4,
                    ImGuiTableFlags_BordersOuter |
                    ImGuiTableFlags_BordersInnerV |
                    ImGuiTableFlags_RowBg |
                    ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn(LOC("Time"),  ImGuiTableColumnFlags_WidthFixed,  52.0f);
                ImGui::TableSetupColumn(LOC("Name"),  ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn(LOC("Int"),   ImGuiTableColumnFlags_WidthFixed,  36.0f);
                ImGui::TableSetupColumn(LOC("Float"), ImGuiTableColumnFlags_WidthFixed,  52.0f);
                ImGui::TableHeadersRow();
                for (const auto& ev : clip->events) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::Text("%.3f", ev.time);
                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(ev.name.c_str());
                    ImGui::TableNextColumn();
                    ImGui::Text("%d", ev.intParam);
                    ImGui::TableNextColumn();
                    ImGui::Text("%.2f", ev.floatParam);
                }
                ImGui::EndTable();
            }
        } else {
            ImGui::TextDisabled("%s", LOCT("(no events)"));
        }
    }

    // Reimport
    ImGui::Spacing();
    ImGui::Separator();
    {
        namespace fs = std::filesystem;
        const fs::path animPath  = util::path_util::FromUtf8(absPath);
        const fs::path parentDir = animPath.parent_path();
        // "Model@Clip.anim" → "Model" が FBX stem
        const std::string stem = util::path_util::ToUtf8(animPath.stem());
        const std::string baseStem = stem.find('@') != std::string::npos
            ? stem.substr(0, stem.find('@')) : stem;
        std::string fbxCandidate;
        for (const auto* fbxExt : {".fbx", ".FBX", ".obj", ".OBJ", ".gltf", ".GLTF", ".glb", ".GLB"}) {
            const fs::path c = parentDir / (baseStem + fbxExt);
            if (util::file_io::Exists(c)) {
                fbxCandidate = util::path_util::ToUtf8(c);
                break;
            }
            const fs::path cp = parentDir.parent_path() / (baseStem + fbxExt);
            if (util::file_io::Exists(cp)) {
                fbxCandidate = util::path_util::ToUtf8(cp);
                break;
            }
        }
        if (fbxCandidate.empty()) {
            ImGui::TextDisabled("%s", LOCT("Source: (not found)"));
        } else {
            const std::string label =
                LOCT("Reimport from ") + util::path_util::GetFilename(fbxCandidate);
            if (ImGui::Button(label.c_str())) {
                ctx.requests.Post(request::OpenImportModal{ fbxCandidate });
            }
        }
    }

    // Preview
    // 同じフォルダー階層のモデル (.fbx / .fzasset) を自動解決してクリップを再生する。
    ImGui::SeparatorText(LOC("Preview"));
    if (!DrawAnimationPreviewWidget(ctx, 240.0f)) {
        widgets::NoteText(LOCT("No companion model found for this clip."));
    }
}

} // namespace fbzz::editor
