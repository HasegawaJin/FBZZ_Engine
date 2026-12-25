/// @file    InspectorAvatarMaskUndo.cpp
/// @brief   Avatar Mask Inspector の Undo 記録と Apply / Revert 帯。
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

namespace fbzz::editor::inspector_mask {

void AvatarMaskEditor::PushUndoCommand(const asset::AvatarMaskAsset& before, const asset::AvatarMaskAsset& after)
{
    if (!m_ctx.undoStack || before == after) {
        return;
    }
    PrepareForSave();
    const asset::AvatarMaskAsset normalizedAfter = m_mask;
    if (before == normalizedAfter) {
        return;
    }

    EditorContext* context = &m_ctx;
    const std::string capturedPath = m_absPath;
    auto* liveMask = &m_state.draft;
    std::string* livePath = &m_state.path;
    auto* liveWriteTime = &m_state.writeTime;
    auto apply = [context, capturedPath, liveMask, livePath, liveWriteTime](
                     const asset::AvatarMaskAsset& value) {
        // 別の .mask を選択中に古い履歴を実行しても、現在表示中の値を壊さない。
        auto draft = *livePath == capturedPath ? *liveMask
            : AssetDirtyRegistry::FindDraft<asset::AvatarMaskAsset>(capturedPath);
        if (!draft) {
            draft = std::make_shared<asset::AvatarMaskAsset>();
        }
        *draft = value;
        AssetDirtyRegistry::RegisterDraft(capturedPath,
            util::path_util::GetFilename(capturedPath), "MASK", draft,
            [capturedPath](const asset::AvatarMaskAsset& mask) {
                return asset::SaveAvatarMaskAsset(capturedPath, mask);
            });
        if (!AssetDirtyRegistry::Save(capturedPath)) {
            return;
        }

        if (*livePath == capturedPath) {
            std::error_code error;
            *liveWriteTime = std::filesystem::last_write_time(
                capturedPath, error);
        }
        AssetDirtyRegistry::MarkClean(capturedPath);
        context->requests.Post(request::RefreshAssetBrowser{});
    };
    m_ctx.undoStack->Push(std::make_unique<LambdaCommand>(
        "Edit Avatar Mask",
        [apply, normalizedAfter]() { apply(normalizedAfter); },
        [apply, before]() { apply(before); }));
}

void AvatarMaskEditor::RecordUndo()
{
    const ImGuiID maskActiveAfter = ImGui::GetActiveID();
    if (!m_canRecordUndo) {
        m_state.undo.active = false;
        m_state.undo.changed = false;
    } else {
        // アセットを切り替えたときに、前の .mask の操作と現在の操作を混ぜない。
        if (m_state.undo.active && m_state.undo.path != m_absPath) {
            m_state.undo.active = false;
        }

        if (!m_state.undo.active) {
            if (maskActiveAfter != 0 && maskActiveAfter != m_activeBefore) {
                m_state.undo.path = m_absPath;
                m_state.undo.before = m_before;
                m_state.undo.activeId = maskActiveAfter;
                m_state.undo.active = true;
                m_state.undo.changed = m_dirty;
            } else if (m_dirty) {
                // プリセット適用、ノードの一括変更、追加/削除などの即時操作。
                PushUndoCommand(m_before, m_mask);
            }
        } else if (maskActiveAfter == m_state.undo.activeId) {
            m_state.undo.changed |= m_dirty;
        } else {
            // 入力を離したフレームで、操作全体の before/after を 1 件に確定する。
            m_state.undo.changed |= m_dirty;
            if (m_state.undo.changed) {
                PushUndoCommand(m_state.undo.before, m_mask);
            }
            m_state.undo.active = false;
            m_state.undo.changed = false;
            if (maskActiveAfter != 0) {
                m_state.undo.path = m_absPath;
                m_state.undo.before = m_mask;
                m_state.undo.activeId = maskActiveAfter;
                m_state.undo.active = true;
                m_state.undo.changed = m_dirty;
            }
        }
    }
}

void AvatarMaskEditor::DrawApplyBar()
{
    RecordUndo();

    ImGui::Spacing();
    const bool isMaskDirty = AssetDirtyRegistry::IsDirty(m_absPath) || m_dirty;
    if (m_dirty) {
        PrepareForSave();
        AssetDirtyRegistry::RegisterDraft(
            m_absPath, util::path_util::GetFilename(m_absPath), "MASK",
            m_state.draft, [path = m_absPath, livePath = &m_state.path,
             liveWriteTime = &m_state.writeTime](const asset::AvatarMaskAsset& maskCopy) {
                const bool saved = asset::SaveAvatarMaskAsset(path, maskCopy);
                if (saved && *livePath == path) {
                    std::error_code error;
                    *liveWriteTime = std::filesystem::last_write_time(path, error);
                }
                return saved;
            });
    }
    if (ImGui::Button(LOC("Apply")) ||
        (isMaskDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
        PrepareForSave();
        if (asset::SaveAvatarMaskAsset(m_absPath, m_mask)) {
            std::error_code error;
            m_state.writeTime = std::filesystem::last_write_time(m_absPath, error);
            AssetDirtyRegistry::MarkClean(m_absPath);
            m_ctx.requests.Post(request::RefreshAssetBrowser{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Revert"))) {
        m_mask = asset::AvatarMaskAsset{};
        (void)asset::LoadAvatarMaskAsset(m_absPath, m_mask);
        std::error_code error;
        m_state.writeTime = std::filesystem::last_write_time(m_absPath, error);
        m_state.undo.active = false;
        m_state.undo.changed = false;
        AssetDirtyRegistry::MarkClean(m_absPath);
    }
    if (isMaskDirty) {
        ImGui::SameLine();
        ImGui::TextColored({ 1.0f, 0.8f, 0.2f, 1.0f }, "%s", LOCT("Modified"));
    }
}

} // namespace fbzz::editor::inspector_mask
