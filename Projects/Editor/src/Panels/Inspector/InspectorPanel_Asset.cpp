/// @file    InspectorPanel_Asset.cpp
/// @brief   Asset Browser から選択したファイル用 Inspector の入口。アセット種別ごとの描画関数へ振り分ける。
/// @author  Hasegawa Jin
/// @date    2026-06-07
#include <Editor/Inspector/Widgets/PropertyControls.hpp>
#include <Engine/Scene/Components/Particles/ParticleEmitter.hpp>
#include "InspectorCommon.hpp"
#include "InspectorMultiEdit.hpp"
#include "InspectorPrefabOverrideCache.hpp"
#include "InspectorTerrainWaterState.hpp"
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
#include "InspectorAssetDataSave.hpp"
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

using inspector_asset::SynchronizeDataAssetProject;

/// AssetInspectorState が完全型になるこの翻訳単位で、unique_ptr メンバーの生成と破棄を実体化する。
InspectorPanel::InspectorPanel() = default;
InspectorPanel::~InspectorPanel() = default;

void InspectorPanel::DrawAssetInspector(EditorContext& ctx, const std::string& assetPath)
{
    if (!m_assetState) {
        m_assetState = std::make_unique<AssetInspectorState>();
    }
    AssetInspectorState& inspectorState = *m_assetState;
    SynchronizeDataAssetProject(ctx);
    // 原本のパスから種別を引く。原本 (モデル・画像) は隣の .meta を描くので、種別の判定は原本と sidecar で 2 回行う。
    const asset::AssetKind sourceKind = asset::ClassifyAssetPath(assetPath);
    const bool isModelSource = sourceKind == asset::AssetKind::Model;
    // 速度場として焼いた .png は画像ではなく速度場アセットとして描くので、画像の原本から除く。
    const bool isTextureSource = asset::IsImageSourceKind(sourceKind) && !asset::IsVectorFieldPng(assetPath);

    // Unity と同様に、Project で原本を選択したまま隣接 .meta の Import Settings を描画する。
    // 非表示 sidecar を選び直す操作や別ウィンドウを挟まず、全 raw 形式で同じ編集体験にする。
    const std::string absPath =
        (isModelSource || isTextureSource) ? asset::MetaSidecarPath(assetPath) : assetPath;
    const std::string filename = util::path_util::GetFilename(assetPath);
    const std::string ext =
        util::StringUtils::ToLower(util::path_util::GetExtension(absPath));
    const asset::AssetKind kind = asset::ClassifyAssetPath(absPath);

    // deselect 自動保存: 前回の .mat が dirty のまま別アセットへ移動したときに保存する。
    // Save 押し忘れを解消しつつ mid-drag 中の大量書き込みを避けるため、選択が外れたタイミング
    // (本関数が別パスで呼ばれた瞬間) に保存する。
    if (!m_inspectedAssetPath.empty() &&
        m_inspectedAssetPath != absPath &&
        asset::ClassifyAssetPath(m_inspectedAssetPath) == asset::AssetKind::Material &&
        AssetDirtyRegistry::IsDirty(m_inspectedAssetPath))
    {
        if (material_edit_detail::SaveAssetSnapshot(m_inspectedAssetPath, m_inspectedMat)) {
            AssetDirtyRegistry::MarkClean(m_inspectedAssetPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
    }

    ImGui::TextUnformatted(filename.c_str());
    widgets::TextWrapped("%s", assetPath.c_str());
    const char* saveMode = nullptr;
    if (kind == asset::AssetKind::Material || kind == asset::AssetKind::PhysicsMaterial) {
        saveMode = LOCT("Changes are saved when editing finishes.");
    } else if (isModelSource || isTextureSource || kind == asset::AssetKind::AvatarMask) {
        saveMode = LOCT("Use Apply to save changes.");
    } else if (kind == asset::AssetKind::Terrain) {
        saveMode = LOCT("Use Save to write changes to disk.");
    }
    if (saveMode) {
        const bool modified = AssetDirtyRegistry::IsDirty(absPath);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(modified ? ThemeColor::Warning : ThemeColor::TextMuted));
        widgets::TextWrapped("%s%s%s", modified ? LOCT("Unsaved changes") : "", modified ? " · " : "", saveMode);
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    // 速度場として焼いた .png は、拡張子は画像でも中身は速度場なので、種別を速度場に読み替える。
    const asset::AssetKind inspectedKind =
        (kind == asset::AssetKind::Texture && asset::IsVectorFieldPng(absPath)) ? asset::AssetKind::VelocityField : kind;
    switch (inspectedKind) {
    case asset::AssetKind::Material:
        DrawMaterialAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::Vfx:
        DrawVfxAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::AnimatorController:
        DrawAnimatorControllerAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::Model:
        DrawModelSourceAssetInspector(ctx, absPath, ext);
        break;
    case asset::AssetKind::BakedModel:
        DrawBakedModelAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::Animation:
        DrawAnimationAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::Meta:
        DrawImportSettingsAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::Texture:
    case asset::AssetKind::CompressedTexture:
    case asset::AssetKind::HdrTexture:
        DrawTextureAssetInspector(ctx, absPath, ext, inspectorState);
        break;
    case asset::AssetKind::AvatarMask:
        DrawAvatarMaskAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::Terrain:
        DrawTerrainAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::TerrainPaint:
        DrawTerrainPaintAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::MeshInstances:
        DrawMeshInstancesAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::DataAsset:
        DrawDataAssetInspector(ctx, absPath);
        break;
    case asset::AssetKind::Audio:
        DrawAudioClipAssetInspector(absPath, inspectorState);
        break;
    case asset::AssetKind::Synth:
        DrawSynthAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::Font:
        DrawFontAssetInspector(ctx, absPath, ext);
        break;
    case asset::AssetKind::Curve:
    case asset::AssetKind::Gradient:
        DrawCurveAssetInspector(absPath, ext, inspectorState);
        break;
    case asset::AssetKind::PhysicsMaterial:
        DrawPhysicsMaterialAssetInspector(ctx, absPath, inspectorState);
        break;
    case asset::AssetKind::Fluid:
        DrawFluidAssetInspector(absPath, ctx.resources, ctx.imguiRenderer);
        break;
    case asset::AssetKind::VelocityField:
        DrawVelocityFieldAssetInspector(absPath, ext, inspectorState);
        break;
    default:
        // 専用の Inspector が無い種別。拡張子だけを示す。
        ImGui::TextDisabled(LOCT("Type: %s"), ext.c_str());
        ImGui::Spacing();
        widgets::NoteText(LOCT("Drag from Asset Browser to assign to a field."));
        break;
    }
}

} // namespace fbzz::editor
