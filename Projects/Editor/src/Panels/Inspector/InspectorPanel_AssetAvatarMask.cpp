/// @file    InspectorPanel_AssetAvatarMask.cpp
/// @brief   .mask アセット用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "InspectorAvatarMaskEditor.hpp"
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

void InspectorPanel::DrawAvatarMaskAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    // Avatar Mask (.mask) の設定欄
    // 上半身だけ / 下半身だけの制御はこのアセットが入口。ボーンパスを手書きさせず、
    // Humanoid プリセットで一括生成し、必要なら個別に weight と blendDepth を詰める。
    ImGui::TextDisabled("%s", LOCT("Type: Avatar Mask"));
    ImGui::Spacing();

    auto& maskDraft = inspectorState.mask.draft;
    auto& maskDiscardEpoch = inspectorState.mask.discardEpoch;
    auto& s_maskPath = inspectorState.mask.path;
    auto& s_maskAnchorNode = inspectorState.mask.anchorNode;
    auto& s_maskSelectedPath = inspectorState.mask.selectedPath;
    auto& s_maskWriteTime = inspectorState.mask.writeTime;
    std::error_code maskTimeError;
    const auto currentMaskWriteTime = std::filesystem::last_write_time(absPath, maskTimeError);
    const bool maskExternallyUpdated = !maskTimeError
        && currentMaskWriteTime != s_maskWriteTime
        && !AssetDirtyRegistry::IsDirty(absPath);
    bool maskReloaded = false;
    if (!maskDraft || s_maskPath != absPath || maskExternallyUpdated
        || maskDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        s_maskPath = absPath;
        s_maskAnchorNode = -1;
        s_maskSelectedPath.clear();
        ClearAnimationMaskPreviewSelection(ctx);
        maskDraft = AssetDirtyRegistry::FindDraft<asset::AvatarMaskAsset>(absPath);
        if (!maskDraft) {
            maskDraft = std::make_shared<asset::AvatarMaskAsset>();
            if (!asset::LoadAvatarMaskAsset(absPath, *maskDraft)) {
                maskDraft->name = util::path_util::GetFilename(absPath);
            }
        }
        s_maskWriteTime = currentMaskWriteTime;
        maskDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
        maskReloaded = true;
    }

    inspector_mask::AvatarMaskEditor editor(ctx, inspectorState.mask, absPath, maskReloaded);
    editor.DrawDefaultInclude();
    editor.DrawSkeletonSource();
    editor.DrawPresetButtons();
    editor.DrawSavedPresets();
    editor.DrawBodyParts();
    editor.DrawQuickActions();
    editor.DrawHierarchy();
    editor.DrawAdvancedRules();
    editor.DrawApplyBar();

    // .mask 選択時は Inspector の最下部で、現在の編集状態をそのまま可視化する。
    // 別 Preview ウィンドウへ切り替えずに、木構造の変更結果とメッシュの色を同じ視線で
    // 確認できるようにする。保存前の draft を渡すため即時反映される。
    ImGui::SeparatorText(LOC("Animation Mask Preview"));
    widgets::NoteText(LOCT("FBX mesh is colored by effective mask weight."));
    ImGui::TextColored(ImVec4(0.90f, 0.20f, 0.20f, 1.0f), "%s", LOCT("0.0 Excluded"));
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.90f, 0.85f, 0.20f, 1.0f), "%s", LOCT("0.5 Blended"));
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.20f, 0.90f, 0.35f, 1.0f), "%s", LOCT("1.0 Included"));

    auto& s_animationMaskPreview = inspectorState.mask.preview;
    const float previewHeight =
        (std::max)(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing(), 180.0f);
    if (!s_animationMaskPreview.DrawPreview(ctx, absPath, *inspectorState.mask.draft, previewHeight)) {
        widgets::NoteText(LOCT("Specify an FBX and a .mask to preview."));
    }
}

} // namespace fbzz::editor
