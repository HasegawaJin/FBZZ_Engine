/// @file    InspectorAvatarMaskEditor.cpp
/// @brief   Avatar Mask Inspector の編集セッションの初期化。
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

namespace fbzz::editor::inspector_mask {

AvatarMaskEditor::AvatarMaskEditor(EditorContext& ctx, AvatarMaskInspectorState& state, const std::string& absPath,
                                   bool reloaded)
    : m_ctx(ctx)
    , m_state(state)
    , m_absPath(absPath)
    , m_mask(*state.draft)
{
    std::string previewSelectionPath;
    if (ConsumeAnimationMaskPreviewSelection(previewSelectionPath)) {
        m_state.selectedPath = std::move(previewSelectionPath);
    }

    // .mask も他の Inspector アセットと同じく、1 回のウィジェット操作を 1 件の Undo
    // コマンドとして記録する。毎フレーム積むと Weight 入力中に中間値が大量に残り、
    // Apply 前の編集を Undo/Redo したとき表示と保存先が食い違う。
    if (reloaded) {
        m_state.undo = {};
    }
    m_canRecordUndo = CanRecordEditorUndo(m_ctx);
    m_before = m_mask;
    m_activeBefore = ImGui::GetActiveID();
    const asset::Model* maskModel = m_mask.skeletonSourcePath.empty()
        ? nullptr : asset::AssetManager::LoadAndGet<asset::Model>(m_mask.skeletonSourcePath);
    m_skeleton = (maskModel && maskModel->skeleton) ? maskModel->skeleton.get() : nullptr;
    if (m_state.anchorSourcePath != m_mask.skeletonSourcePath) {
        m_state.anchorSourcePath = m_mask.skeletonSourcePath;
        m_state.anchorNode = -1;
    }
    m_currentSourceSignature = BuildSourceSignature(m_mask.skeletonSourcePath);
    m_sourceSignatureMissing = !m_mask.skeletonSourcePath.empty() && m_mask.skeletonSourceSignature.empty();
    m_sourceChanged = !m_sourceSignatureMissing && !m_currentSourceSignature.empty()
        && m_currentSourceSignature != m_mask.skeletonSourceSignature;
}

} // namespace fbzz::editor::inspector_mask
