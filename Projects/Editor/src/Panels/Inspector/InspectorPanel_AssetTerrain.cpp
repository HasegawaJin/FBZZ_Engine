/// @file    InspectorPanel_AssetTerrain.cpp
/// @brief   .terrain アセット用 Inspector の描画。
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

void InspectorPanel::DrawTerrainAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    // .terrain アセット
    // オンディスク形式は scene::TerrainAssetSerializer が読み書きする TOML。SceneSerializer /
    // ランタイムも同じ経路でロードするため Inspector もこれを使う。旧 asset::FzTerrainSerializer は
    // バイナリ "FZTN" 形式で、TOML を読めず保存するとファイルを破壊する。
    ImGui::TextDisabled("%s", LOCT("Type: Terrain Asset"));
    ImGui::Spacing();

    auto& terrainDraft = inspectorState.terrain.draft;
    auto& terrainDiscardEpoch = inspectorState.terrain.discardEpoch;
    auto& s_terrainPath = inspectorState.terrain.path;
    auto& s_terrainLoaded = inspectorState.terrain.loaded;
    bool terrainDirty = false;

    if (!terrainDraft || s_terrainPath != absPath
        || terrainDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        s_terrainPath   = absPath;
        terrainDraft = AssetDirtyRegistry::FindDraft<scene::TerrainComponent>(absPath);
        s_terrainLoaded = terrainDraft != nullptr;
        if (!terrainDraft) {
            terrainDraft = std::make_shared<scene::TerrainComponent>();
            s_terrainLoaded = scene::TerrainAssetSerializer::Load(absPath, *terrainDraft);
        }
        terrainDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
    }

    if (!s_terrainLoaded) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, "%s", LOCT("Load failed"));
    } else {
        auto& ta = *terrainDraft;

        ImGui::SeparatorText(LOC("Geometry"));
        property::LabelText("Columns",    "%d", ta.columns);
        property::LabelText("Rows",       "%d", ta.rows);
        property::LabelText("Cell Size",  "%.2f m", ta.cellSize);
        property::LabelText("Max Height", "%.2f m", ta.maxHeight);
        property::LabelText("Chunk Size", "%d", ta.chunkSize);
        const float worldW = static_cast<float>(ta.columns - 1) * ta.cellSize;
        const float worldH = static_cast<float>(ta.rows    - 1) * ta.cellSize;
        property::LabelText("World Size", "%.0f m × %.0f m", worldW, worldH);

        if (!ta.heightData.empty()) {
            ImGui::SeparatorText(LOC("Height Data"));
            float hMin =  1e9f, hMax = -1e9f;
            for (float v : ta.heightData) {
                if (v < hMin) {
                    hMin = v;
                }
                if (v > hMax) {
                    hMax = v;
                }
            }
            const float hRange = ta.maxHeight;
            property::LabelText("Points", "%zu", ta.heightData.size());
            property::LabelText("Min",    "%.2f m", hMin * hRange);
            property::LabelText("Max",    "%.2f m", hMax * hRange);
        }

        ImGui::SeparatorText(LOC("Holes"));
        property::LabelText("Hole Cells", "%zu / %zu", ta.CountHoles(), ta.CellCount());

        ImGui::SeparatorText(LOC("Layer Materials"));
        property::LabelText("Layers", "%d", ta.LayerCount());
        if (property::SliderFloat("Height Blend Depth", &ta.heightBlendDepth, 0.01f, 1.0f, "%.2f")) {
            terrainDirty = true;
        }
        int pendingRemove = -1;
        for (int li = 0; li < ta.LayerCount(); ++li) {
            ImGui::PushID(li);
            const std::string layerLabel = "Layer " + std::to_string(li);
            if (property::AssetPathField(layerLabel.c_str(), ta.layerMaterials[static_cast<size_t>(li)], ".mat", ctx.projectRoot)) {
                terrainDirty = true;
            }
            ImGui::BeginDisabled(ta.LayerCount() <= 1);
            if (ImGui::SmallButton(LOC("Remove"))) {
                pendingRemove = li;
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        // 添字と PushID がずれないよう、削除はループの外で 1 つだけ当てる。
        if (pendingRemove >= 0 && ta.RemoveLayer(pendingRemove)) {
            terrainDirty = true;
        }
        ImGui::BeginDisabled(ta.LayerCount() >= scene::TERRAIN_MAX_LAYERS);
        if (ImGui::Button(LOC("Add Layer")) && ta.AddLayer(DefaultTerrainLayerMaterialPath(ta.LayerCount())) >= 0) {
            terrainDirty = true;
        }
        ImGui::EndDisabled();

        if (terrainDirty) {
            AssetDirtyRegistry::RegisterDraft(
                absPath,
                util::path_util::GetFilename(absPath),
                "TERRAIN", terrainDraft,
                [path = absPath](const scene::TerrainComponent& terrain) {
                    return scene::TerrainAssetSerializer::Save(terrain, path);
                });
        }

        ImGui::Spacing();
        const bool isTerrainDirty = AssetDirtyRegistry::IsDirty(absPath) || terrainDirty;
        if (ImGui::Button(LOC("Save .terrain")) ||
            (isTerrainDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
            if (scene::TerrainAssetSerializer::Save(ta, absPath)) {
                AssetDirtyRegistry::MarkClean(absPath);
            }
        }
        if (isTerrainDirty) {
            ImGui::SameLine();
            ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "%s", LOCT("Modified"));
        }
    }
}

} // namespace fbzz::editor
