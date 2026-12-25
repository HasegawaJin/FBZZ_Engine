/// @file    InspectorPanel_AssetFontCurve.cpp
/// @brief   フォントと .curve / .gradient 用 Inspector の描画。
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
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

void InspectorPanel::DrawFontAssetInspector(EditorContext& ctx, const std::string& absPath, const std::string& ext)
{
    ImGui::TextDisabled(LOCT("Type: Font (%s)"), ext.c_str());
    ImGui::SeparatorText(LOC("Preview"));
    m_fontPreview.Draw(ctx, absPath, 240.0f);
}

void InspectorPanel::DrawCurveAssetInspector(const std::string& absPath, const std::string& ext, AssetInspectorState& inspectorState)
{
    auto& preview = inspectorState.curvePreview;
    std::error_code ec;
    const auto writeTime = std::filesystem::last_write_time(
        util::path_util::FromUtf8(absPath), ec);
    const auto resolvedTime = ec ? std::filesystem::file_time_type{} : writeTime;
    if (preview.path != absPath || preview.lastWriteTime != resolvedTime) {
        preview = {};
        preview.path = absPath;
        preview.lastWriteTime = resolvedTime;
        preview.valid = asset::LoadParticleCurveAssetFile(absPath, preview.asset);
    }
    const bool hasPayload = preview.valid &&
        (asset::ClassifyAssetExtension(ext) == asset::AssetKind::Curve ? preview.asset.hasCurve : preview.asset.hasGradient);
    if (!hasPayload) {
        ImGui::TextColored({1.0f, 0.3f, 0.3f, 1.0f}, LOCT("Failed to load %s preview"), ext.c_str());
        return;
    }
    ImGui::TextDisabled(LOCT("Type: %s"), asset::ClassifyAssetExtension(ext) == asset::AssetKind::Curve ? LOCT("Curve") : LOCT("Gradient"));
    ImGui::SeparatorText(LOC("Preview"));
    const ImVec2 size{ std::max(1.0f, ImGui::GetContentRegionAvail().x),
                       asset::ClassifyAssetExtension(ext) == asset::AssetKind::Curve ? 180.0f : 80.0f };
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(size);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    if (asset::ClassifyAssetExtension(ext) == asset::AssetKind::Curve) {
        curvepreview::DrawCurve(draw, preview.asset.curve, origin, size);
    } else {
        curvepreview::DrawGradient(draw, preview.asset.gradient, origin, size);
    }
}

} // namespace fbzz::editor
