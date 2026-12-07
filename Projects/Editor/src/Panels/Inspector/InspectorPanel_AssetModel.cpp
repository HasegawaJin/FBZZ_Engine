/// @file    InspectorPanel_AssetModel.cpp
/// @brief   モデル原本と統合モデル (.fzasset) 用 Inspector の描画。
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
#include <Engine/Core/Platform/Application.hpp>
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

void InspectorPanel::DrawModelSourceAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext)
{
    namespace fs = std::filesystem;
    const fs::path    p         = util::FileSystem::PathFromUtf8(absPath);
    const std::string stem      = util::FileSystem::PathToUtf8(p.stem());
    // 物理 .fzasset は Library/Baked に隔離されているため、論理パスの解決を通して確認する。
    const bool imported = util::FileSystem::Exists(
        asset::AssetManager::ResolveAssetPath(util::FileSystem::PathToUtf8(
            p.parent_path() / p.stem() / (stem + asset::FZASSET_EXTENSION))));

    ImGui::TextDisabled("Type: 3D Model Source (%s)", ext.c_str());
    ImGui::Spacing();

    if (imported) {
        ImGui::TextColored({ 0.3f, 0.9f, 0.3f, 1.0f }, "Status: Imported");
        ImGui::Spacing();
        if (ImGui::Button("Reimport...")) {
            ctx.requests.Post(request::OpenImportModal{ absPath });
        }

        const auto handle = asset::AssetManager::Load<asset::ModelAsset>(absPath);
        if (const auto* m = asset::AssetManager::Get(handle)) {
            ImGui::SeparatorText("Info");
            property::LabelText("LODs",      "%u",  m->LodCount());
            property::LabelText("Skinned",   "%s",  m->IsSkinned() ? "Yes" : "No");
            property::LabelText("Mat Slots", "%zu", m->materialSlotNames.size());
            if (m->IsSkinned() && m->skeleton) {
                property::LabelText("Skeleton Nodes", "%zu", m->skeleton->nodes.size());
            }
        }

        // クリップを持つスキンモデルはその場で再生確認できるようにする。
        if (const asset::Model* previewModel = asset::AssetManager::LoadAndGet<asset::Model>(absPath);
            previewModel && previewModel->skeleton && !previewModel->clips.empty()) {
            ImGui::SeparatorText("Animation Preview");
            DrawAnimationPreviewWidget(ctx, 240.0f);
        }
    } else {
        ImGui::TextColored({ 1.0f, 0.6f, 0.1f, 1.0f }, "Status: Not Imported");
        ImGui::Spacing();
        if (ImGui::Button("Import...")) {
            ctx.requests.Post(request::OpenImportModal{ absPath });
        }
    }
}

void InspectorPanel::DrawBakedModelAssetInspector(EditorContext& ctx, const std::string& absPath)
{
    // .model バイナリ
    ImGui::TextDisabled("Type: FBZZ Model Asset");
    ImGui::Spacing();

    const auto handle = asset::AssetManager::Load<asset::ModelAsset>(absPath);
    if (!handle.IsValid()) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "Load failed");
    } else if (const auto* m = asset::AssetManager::Get(handle)) {
        ImGui::SeparatorText("Info");
        property::LabelText("LODs",      "%u",  m->LodCount());
        property::LabelText("Skinned",   "%s",  m->IsSkinned() ? "Yes" : "No");
        property::LabelText("Mat Slots", "%zu", m->materialSlotNames.size());

        // スケルトン情報
        if (m->IsSkinned() && m->skeleton) {
            ImGui::SeparatorText("Skeleton");
            property::LabelText("Nodes", "%zu", m->skeleton->nodes.size());
        }

        // LOD / サブメッシュ一覧
        ImGui::SeparatorText("Meshes");
        for (uint32_t lodIdx = 0; lodIdx < m->LodCount(); ++lodIdx) {
            const auto& lod = m->lods[lodIdx];
            const std::string lodLabel =
                lodIdx == 0
                ? std::string("LOD 0  (primary)")
                : std::string("LOD ") + std::to_string(lodIdx)
                  + "  (screen < " + std::to_string(lod.screenSizeThreshold).substr(0, 4) + ")";
            if (ImGui::TreeNodeEx(lodLabel.c_str(),
                    lodIdx == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0)) {
                for (int si = 0; si < (int)lod.submeshes.size(); ++si) {
                    const auto& sm = lod.submeshes[si];
                    const char* slotName =
                        sm.materialSlotIndex < m->materialSlotNames.size()
                        ? m->materialSlotNames[sm.materialSlotIndex].c_str()
                        : "?";
                    const uint32_t verts = sm.mesh ? sm.mesh->vertexCount : 0;
                    const uint32_t tris  = sm.mesh ? sm.mesh->indexCount / 3 : 0;
                    ImGui::TextDisabled("[%d]", si);
                    ImGui::SameLine();
                    ImGui::Text("%s", slotName);
                    ImGui::SameLine();
                    ImGui::TextDisabled("%u verts  %u tris", verts, tris);
                }
                ImGui::TreePop();
            }
        }

        // マテリアルスロット
        if (!m->materialSlotNames.empty()) {
            ImGui::SeparatorText("Material Slots");
            for (const auto& slotName : m->materialSlotNames) {
                ImGui::TextDisabled("  %s  ->  (unbound)", slotName.c_str());
            }
        }

        // クリップを持つスキンモデルはその場で再生確認できるようにする。
        if (const asset::Model* previewModel = asset::AssetManager::LoadAndGet<asset::Model>(absPath);
            previewModel && previewModel->skeleton && !previewModel->clips.empty()) {
            ImGui::SeparatorText("Animation Preview");
            DrawAnimationPreviewWidget(ctx, 240.0f);
        }
    }

    // Reimport
    ImGui::Spacing();
    ImGui::Separator();
    {
        namespace fs = std::filesystem;
        const fs::path modelPath = util::FileSystem::PathFromUtf8(absPath);
        const std::string stem   = util::FileSystem::PathToUtf8(modelPath.stem());
        const fs::path parentDir = modelPath.parent_path();
        std::string fbxCandidate;
        for (const auto* fbxExt : {".fbx", ".FBX", ".obj", ".OBJ", ".gltf", ".GLTF", ".glb", ".GLB"}) {
            const fs::path c = parentDir / (stem + fbxExt);
            if (util::FileSystem::Exists(c)) {
                fbxCandidate = util::FileSystem::PathToUtf8(c);
                break;
            }
            const fs::path cp = parentDir.parent_path() / (stem + fbxExt);
            if (util::FileSystem::Exists(cp)) {
                fbxCandidate = util::FileSystem::PathToUtf8(cp);
                break;
            }
        }
        if (fbxCandidate.empty()) {
            ImGui::TextDisabled("Source: (not found)");
        } else {
            const std::string label =
                "Reimport from " + util::FileSystem::GetFilename(fbxCandidate);
            if (ImGui::Button(label.c_str())) {
                ctx.requests.Post(request::OpenImportModal{ fbxCandidate });
            }
        }
    }
}

} // namespace fbzz::editor
