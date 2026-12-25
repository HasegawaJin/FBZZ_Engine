/// @file    InspectorPanel_AssetPhysicsMaterial.cpp
/// @brief   .physmat アセット用 Inspector の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorAssetDataSave.hpp"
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

namespace fbzz::editor {

using inspector_asset::DataAssetFrame;
using inspector_asset::DataAssetState;
using inspector_asset::QueuePhysicsMaterialSave;

void InspectorPanel::DrawPhysicsMaterialAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    // PhysicsMaterial (共有物理マテリアル)
    // AssetManager 上の実体を直接編集する。ColliderComponent::ResolvePhysicsMaterial() が
    // 毎フレーム同じキャッシュから値を引くため、書き換えれば参照している全コライダーの
    // 物性が再ロードもシーン再生も挟まずその場で変わる (アセットを共有にした本来の狙い)。
    const std::string relPath = NormalizeAssetPath(absPath);
    const auto handle = asset::AssetManager::Load<asset::PhysicsMaterialAsset>(relPath);
    auto* physicsMaterial = asset::AssetManager::Get<asset::PhysicsMaterialAsset>(handle);
    if (!physicsMaterial) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Failed to load .physmat"));
        return;
    }

    // 掴む直前の値を毎フレーム控える (.fzdata と同じ理由: どのウィジェットが
    // 掴まれるかは描画前に分からない)。中身は float 数個なのでコピーは無視できる。
    const bool canRecordUndo = CanRecordEditorUndo(ctx);
    const asset::PhysicsMaterialAsset beforeDraw = *physicsMaterial;
    const ImGuiID activeBefore = ImGui::GetActiveID();

    bool editedByPreset = false;
    if (property::BeginCombo("Preset", physicsMaterial->presetName.empty()
                                        ? "(custom)"
                                        : physicsMaterial->presetName.c_str())) {
        for (int i = 0; i < physics::PhysicsMaterial::PRESET_COUNT; ++i) {
            const char* name = physics::PhysicsMaterial::PresetName(i);
            if (!ImGui::Selectable(name)) {
                continue;
            }
            if (const auto* preset = physics::PhysicsMaterial::PresetAt(i)) {
                physicsMaterial->material   = *preset;
                physicsMaterial->presetName = name;
                editedByPreset = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::Separator();

    // フィールドは共通リフレクタで描く (Inspector と TOML 出力で同じ Reflect を共有)。
    ImGuiReflector reflector;
    reflector.m_projectRoot = ctx.projectRoot;
    physicsMaterial->Reflect(reflector);

    ImGui::Spacing();
    widgets::NoteText(LOCT("When combine rules differ between materials, the one with higher priority is used"));
    widgets::NoteText(LOCT("(Average < Geometric Mean < Minimum < Multiply < Maximum)"));

    // 自動保存 (.fzdata と同じ規則: 操作が終わったフレームで書き戻す)。
    const bool editedThisFrame =
        (GImGui && GImGui->ActiveIdHasBeenEditedThisFrame) || editedByPreset || reflector.m_changed;
    const std::string savePath = asset::AssetManager::ResolveAssetPath(relPath);
    auto& physicsState = DataAssetState();
    if (auto pending = physicsState.pendingPhysics.find(savePath); pending != physicsState.pendingPhysics.end()) {
        pending->second.lastDrawFrame = DataAssetFrame();
    }
    if (editedThisFrame) {
        // プリセット以外の手編集はプリセット由来の表示を外す。
        if (!editedByPreset) {
            physicsMaterial->presetName.clear();
        }
        QueuePhysicsMaterialSave(savePath, handle);
    }

    // Undo: 掴んでから離すまでを 1 操作として積む (.mat / .fzdata と同じ粒度)。
    auto& physmatUndo = inspectorState.physMatUndo;
    const ImGuiID activeAfter = ImGui::GetActiveID();

    auto pushPhysMatCommand = [&ctx, &relPath, &absPath](
        const asset::PhysicsMaterialAsset& before,
        const asset::PhysicsMaterialAsset& after) {
        if (!ctx.undoStack) {
            return;
        }
        EditorContext*    context     = &ctx;
        const std::string capturedRel = relPath;
        const std::string capturedAbs = absPath;
        auto apply = [context, capturedRel, capturedAbs](const asset::PhysicsMaterialAsset& value) {
            const auto h = asset::AssetManager::Load<asset::PhysicsMaterialAsset>(capturedRel);
            auto* target = asset::AssetManager::Get<asset::PhysicsMaterialAsset>(h);
            if (!target) {
                return;
            }
            *target = value;
            // メモリだけ戻すと次のロードで巻き戻るため、ディスクへも書き戻す。
            QueuePhysicsMaterialSave(capturedAbs, h);
            if (AssetDirtyRegistry::Save(capturedAbs)) {
                context->requests.Post(request::RefreshAssetBrowser{});
            }
        };
        ctx.undoStack->Push(std::make_unique<LambdaCommand>(
            "Edit Physics Material",
            [apply, after]() { apply(after); },
            [apply, before]() { apply(before); }));
    };

    if (!canRecordUndo) {
        physmatUndo.active = false;
    } else {
        if (physmatUndo.active && physmatUndo.path != relPath) {
            physmatUndo.active = false;
        }

        if (!physmatUndo.active) {
            if (activeAfter != 0 && activeAfter != activeBefore) {
                physmatUndo.path     = relPath;
                physmatUndo.before   = beforeDraw;
                physmatUndo.activeId = activeAfter;
                physmatUndo.active   = true;
            } else if (editedByPreset) {
                // プリセット適用は掴み→離しの経路に乗らないため、その場で 1 操作にする。
                pushPhysMatCommand(beforeDraw, *physicsMaterial);
            }
        } else if (activeAfter != physmatUndo.activeId) {
            // 掴んでいたウィジェットから手が離れた = 1 操作の終わり。
            pushPhysMatCommand(physmatUndo.before, *physicsMaterial);
            physmatUndo.active = false;
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button(LOC("Save .physmat"))) {
        QueuePhysicsMaterialSave(savePath, handle);
        (void)AssetDirtyRegistry::Save(savePath);
    }
    ImGui::SameLine();
    if (physicsState.physicsFailures.contains(savePath)) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Could not save .physmat"));
    } else
        ImGui::TextDisabled(AssetDirtyRegistry::IsDirty(savePath)
                            ? LOCT("Saving on release...") : LOCT("Auto-saved"));
}

} // namespace fbzz::editor
