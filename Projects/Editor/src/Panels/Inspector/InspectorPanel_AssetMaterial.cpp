/// @file    InspectorPanel_AssetMaterial.cpp
/// @brief   .mat アセット用 Inspector の描画。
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
#include <Core/Util/FileSystem.hpp>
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

void InspectorPanel::DrawMaterialAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    const std::string relPath = NormalizeAssetPath(absPath);
    if (m_inspectedAssetPath != absPath || !m_inspectedMat.IsValid()) {
        m_inspectedAssetPath = absPath;
        m_inspectedMat = asset::AssetManager::Load<asset::MaterialAsset>(relPath);
    }

    if (!m_inspectedMat.IsValid()) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "Failed to load .mat");
        return;
    }

    const auto materialHandle = m_inspectedMat;
    auto materialEdit = material_edit_detail::BeginAssetEdit(materialHandle);
    if (!materialEdit) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "Failed to load .mat");
        return;
    }
    auto& mat = materialEdit->Draft();
    auto& undo = inspectorState.materialUndo;
    const auto initialPublication = asset::ReadMaterialAuthoring(materialHandle);
    if (undo.target != materialHandle || (undo.expected && undo.expected != initialPublication)) {
        undo.active = false;
        undo.changed = false;
        undo.target = materialHandle;
    }
    undo.expected = initialPublication;
    const bool canRecordUndo =
        ctx.undoStack != nullptr && ctx.undoStack->IsRecordingEnabled();
    asset::MaterialAssetAuthoring materialBeforeDraw;
    if (canRecordUndo) {
        materialBeforeDraw = mat;
    } else {
        undo.active = false;
    }
    const ImGuiID activeBefore = ImGui::GetActiveID();
    DrawMaterialAuthoringFields(mat, ctx.resources, ctx.projectRoot);

    // パーティクルの «見た目» はこの .mat が正本。ParticleEmitter からは編集できない。
    if (mat.renderPath == asset::RenderPath::Particle && ctx.flipbookInspector != nullptr) {
        DrawParticleMaterialInspector(*ctx.flipbookInspector, mat, ctx.projectRoot, ctx.resources, ctx.imguiRenderer);
    }

    const auto commit = material_edit_detail::FinishAssetEdit(materialHandle, *materialEdit);
    const bool materialDirty = commit == material_edit_detail::CommitResult::COMMITTED;
    const auto committedPublication = asset::ReadMaterialAuthoring(materialHandle);
    bool materialConflict = commit == material_edit_detail::CommitResult::CONFLICT;
    if (materialConflict) {
        undo.active = false;
        undo.changed = false;
    }
    // AssetBrowser のサムネイルを値変更のたびに追従させる (保存待ちにしない)。
    if (materialDirty) {
        ctx.BumpMaterialPreviewRevision(relPath);
    }

    if (materialDirty && ctx.activeScene) {
        for (auto [mc] : ctx.activeScene->View<scene::MaterialComponent>()) {
            if (NormalizeAssetPath(mc.GetMaterialPath()) == relPath) {
                mc.material.reset();
            }
        }
        for (auto [terrain] : ctx.activeScene->View<scene::TerrainComponent>()) {
            for (const auto& lm : terrain.layerMaterials)
                if (NormalizeAssetPath(lm) == relPath) {
                    terrain.RequestSplatRebuild();
                    terrain.RequestMaterialRebuild();
                    break;
                }
        }
        for (auto [water] : ctx.activeScene->View<scene::WaterComponent>()) {
            if (NormalizeAssetPath(water.materialPath) == relPath) {
                water.texDirty = true;
                water.foamDirty = true;
            }
        }
    }

    // dirty になったら Registry に登録 (deselect 時 or Save All で一括保存できるようにする)
    if (materialDirty) {
        const std::string capturedPath   = absPath;
        const std::string capturedDisplay = NormalizeAssetPath(absPath);
        auto capturedHandle = materialHandle;
        AssetDirtyRegistry::Register(
            capturedPath, capturedDisplay, "MAT",
            [capturedPath, capturedHandle]() {
                return material_edit_detail::SaveAssetSnapshot(capturedPath, capturedHandle);
            });
    }

    if (asset::ReadMaterialAuthoring(materialHandle) != committedPublication) {
        materialConflict = true;
        undo.active = false;
        undo.changed = false;
    }
    undo.expected = asset::ReadMaterialAuthoring(materialHandle);
    const ImGuiID activeAfter = ImGui::GetActiveID();
    auto pushMaterialCommand = [&](const asset::MaterialAssetAuthoring& before,
                                   const asset::MaterialAssetAuthoring& after) {
        if (!ctx.undoStack) {
            return;
        }
        EditorContext* context = &ctx;
        const auto handle = materialHandle;
        const std::string capturedPath = absPath;
        const std::string capturedDisplay = relPath;
        auto persistMaterial = [handle, capturedPath, capturedDisplay](
                                   const asset::MaterialAssetAuthoring& value) {
            if (asset::SaveMaterialAssetToFile(capturedPath, value)) {
                AssetDirtyRegistry::MarkClean(capturedPath);
                return;
            }
            AssetDirtyRegistry::Register(
                capturedPath, capturedDisplay, "MAT",
                [handle, capturedPath]() {
                    return material_edit_detail::SaveAssetSnapshot(capturedPath, handle);
                });
        };
        auto apply = [context, handle, capturedDisplay, persistMaterial](
                         const asset::MaterialAssetAuthoring& value) {
            if (!material_edit_detail::ReplaceAssetAuthoring(handle, value)) {
                return;
            }
            // Save ボタンを廃止した代わりに、Undo/Redo が確定した瞬間に即ディスクへ書く。
            // メモリ上の値と .mat が食い違うと、Undo で戻したつもりが再読み込みで元に戻る
            // (見た目だけの Undo) 事故が起きる。書き込みはウィジェット確定時の 1 回だけ。
            persistMaterial(value);
            if (context->activeScene) {
                for (auto [component] : context->activeScene->View<scene::MaterialComponent>()) {
                    if (NormalizeAssetPath(component.GetMaterialPath()) == capturedDisplay) {
                        component.material.reset();
                    }
                }
                for (auto [terrain] : context->activeScene->View<scene::TerrainComponent>()) {
                    for (const auto& lm : terrain.layerMaterials)
                        if (NormalizeAssetPath(lm) == capturedDisplay) {
                            terrain.RequestSplatRebuild();
                            terrain.RequestMaterialRebuild();
                            break;
                        }
                }
                for (auto [water] : context->activeScene->View<scene::WaterComponent>()) {
                    if (NormalizeAssetPath(water.materialPath) == capturedDisplay) {
                        water.texDirty = true;
                        water.foamDirty = true;
                    }
                }
            }
            context->BumpMaterialPreviewRevision(capturedDisplay);
            context->requests.Post(request::RefreshAssetBrowser{});
        };
        ctx.undoStack->Push(std::make_unique<LambdaCommand>(
            "Edit Material Asset",
            [apply, after]() { apply(after); },
            [apply, before]() { apply(before); }));
        // UndoStack::Push は記録するだけで Do() を呼ばない (mat は既にウィジェットで
        // 直接編集済みのため)。よってここで確定時点の保存を明示的に行う。apply() 内の
        // 保存は Undo/Redo 実行時にのみ効く。
        persistMaterial(after);
        context->requests.Post(request::RefreshAssetBrowser{});
    };
    if (!canRecordUndo || materialConflict) {
        undo.active = false;
        undo.changed = false;
    } else if (!undo.active && activeAfter != 0 && activeAfter != activeBefore) {
        undo.activeId = activeAfter;
        undo.before = materialBeforeDraw;
        undo.active = true;
        undo.changed = materialDirty;
    } else if (undo.active && activeAfter == undo.activeId) {
        undo.changed |= materialDirty;
    } else if (undo.active && activeAfter != undo.activeId) {
        if (undo.changed) {
            pushMaterialCommand(undo.before, mat);
        }
        undo.active = false;
        undo.changed = false;
    } else if (!undo.active && materialDirty && activeAfter == 0) {
        pushMaterialCommand(materialBeforeDraw, mat);
    }

    // Save ボタンは廃止 (Unity ライク: 編集を確定した瞬間に自動保存し、Undo/Redo で
    // 巻き戻せる)。ウィジェットがアクティブな間 (ドラッグ中など) だけ "Modified" を
    // 表示し、フォーカスが外れて pushMaterialCommand が確定すると同時に消える。
    ImGui::Separator();
    const bool isMaterialDirtyNow = AssetDirtyRegistry::IsDirty(absPath);
    if (isMaterialDirtyNow) {
        ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "Modified");
    } else {
        ImGui::TextDisabled("Saved");
    }

    // AnimationPreview と同じく、編集項目を確認した後の Inspector 最下部へ置く。
    // 先頭固定だと Shader / Params / Textures が長い材質ほどプレビューが画面を占有し、
    // 編集対象へ到達しにくくなる。
    ImGui::SeparatorText("Preview");
    if (const auto published = asset::ReadMaterialAuthoring(materialHandle)) {
        m_materialPreview.Draw(ctx, published->Data(), 240.0f);
    }
}

} // namespace fbzz::editor
