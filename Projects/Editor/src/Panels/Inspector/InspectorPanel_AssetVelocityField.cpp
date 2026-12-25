/// @file    InspectorPanel_AssetVelocityField.cpp
/// @brief   速度場アセット用 Inspector の描画。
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
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

void InspectorPanel::DrawVelocityFieldAssetInspector(const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState)
{
    // VectorField (焼いた速度場)
    // 焼き直しは «レシピ → グリッド» の一方通行で、元のレシピはファイルに残らない
    // (残すと «ファイルの中身とレシピのどちらが正か» が生まれる)。ここはあくまで
    // «この設定で焼き直す» ボタンで、開くたびに既定のレシピが表示される。
    const std::string relPath = NormalizeAssetPath(absPath);
    const auto handle = asset::AssetManager::Load<fluid::VectorFieldAsset>(relPath);
    auto* field = asset::AssetManager::Get<fluid::VectorFieldAsset>(handle);
    if (!field) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, LOCT("Failed to load %s"), ext.c_str());
        return;
    }

    ImGui::Text(LOCT("Grid: %u x %u x %u  (%zu vectors)"),
                field->sizeX, field->sizeY, field->sizeZ, field->data.size());
    ImGui::Text(LOCT("Bounds: [%.2f %.2f %.2f] .. [%.2f %.2f %.2f]"),
                field->boundsMin.x, field->boundsMin.y, field->boundsMin.z,
                field->boundsMax.x, field->boundsMax.y, field->boundsMax.z);
    ImGui::Text(LOCT("Max magnitude: %.3f"), field->maxMagnitude);
    // 取り込みで固定解像度へ揃えるので、焼いた解像度と表示は一致しないことがある。
    ImGui::TextDisabled(LOCT("Aligned to %u³ on import (GPU atlas tile size)"),
                        fluid::kVelocityFieldTileResolution);

    ImGui::Spacing();
    ImGui::SeparatorText(LOC("Re-bake"));

    static const char* kRecipeLabels[] = { "Curl", "Vortex", "Tornado", "Sphere", "Turbulence" };
    auto& s_recipe = inspectorState.vectorField.recipe;
    auto& s_resolution = inspectorState.vectorField.resolution;
    auto& s_extents = inspectorState.vectorField.extents;
    auto& s_seed = inspectorState.vectorField.seed;
    auto& s_strength = inspectorState.vectorField.strength;

    property::Combo("Recipe", &s_recipe, kRecipeLabels, IM_ARRAYSIZE(kRecipeLabels));
    property::SliderInt("Resolution", &s_resolution, 8, 64);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(LOCT("Texels per side. 64 gives 262144 vectors.\n"
                               "32 or so is enough for particle turbulence; finer will not show in the picture."));
    property::DragFloat3("Extents [m]", s_extents, 0.05f, 0.01f, 1000.0f);
    property::DragInt("Seed", &s_seed, 1, 1, 100000);
    property::DragFloat("Strength", &s_strength, 0.01f, -100.0f, 100.0f);

    if (ImGui::Button(LOC("Bake and Save"))) {
        fluid::VectorFieldAsset baked;
        fluid::BakeVectorField(static_cast<fluid::VectorFieldRecipe>(s_recipe),
                               static_cast<uint32_t>(s_resolution),
                               { s_extents[0], s_extents[1], s_extents[2] },
                               static_cast<uint32_t>(s_seed), s_strength, baked);
        // 拡張子が .fga でも書き出しは PNG 形式。読み込みだけが両対応で、
        // «Unreal の形式で書き戻す» 用途は無い。
        std::string savePath = absPath;
        if (asset::ClassifyAssetExtension(ext) == asset::AssetKind::VelocityField) {
            savePath = absPath.substr(0, absPath.size() - 4) + "_Velocity.png";
        }
        if (asset::SaveVectorField(savePath, baked)) {
            // ストア上の実体を差し替える。GPU テクスチャは古い物が残るが、
            // ここで手放すと同じフレームに描いているパスが無効ハンドルを引く。
            // 差し替えの正しい手順はプロジェクトの再読み込み。
            asset::AssetManager::Unload<fluid::VectorFieldAsset>(
                NormalizeAssetPath(savePath));
            asset::AssetManager::BumpAssetGeneration();
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled(LOCT("Re-baking changes the flow of every emitter that references this field."));
}

} // namespace fbzz::editor
