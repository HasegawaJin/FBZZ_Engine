/// @file    InspectorAssetDataSave.cpp
/// @brief   データアセットと物理マテリアルの Inspector 編集の保存待ち・Undo 追跡と、InspectorPanel の保存キュー API。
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

namespace inspector_asset {

DataAssetInspectorState& DataAssetState()
{
    static DataAssetInspectorState state;
    return state;
}

int DataAssetFrame()
{
    return GImGui ? ImGui::GetFrameCount() : -1;
}

void SynchronizeDataAssetProject(const EditorContext& ctx)
{
    auto& state = DataAssetState();
    if (state.projectInitialized && state.projectRoot != ctx.projectRoot) {
        state = {};
    }
    state.projectRoot = ctx.projectRoot;
    state.projectInitialized = true;
}

namespace {

/// @note SaveAll は登録簿を走査中に callback を呼ぶため、ここでは登録簿自体を変更しない。
bool SaveQueuedDataAsset(const std::string& absolute)
{
    auto& state = DataAssetState();
    if (auto it = state.pending.find(absolute); it != state.pending.end()) {
        it->second.attempted = true;
    }
    const bool saved = asset::DataAssetRegistry::Save(absolute);
    if (saved) {
        state.pending.erase(absolute);
        state.saveFailures.erase(absolute);
        state.refreshRequested = true;
    } else {
        state.saveFailures.insert(absolute);
    }
    return saved;
}

} // namespace

bool SaveDataAsset(const std::string& path)
{
    InspectorPanel::QueueDataAssetSave(path);
    return AssetDirtyRegistry::Save(asset::AssetManager::ResolveAssetPath(path));
}

void QueuePhysicsMaterialSave(const std::string& path,
                              asset::AssetHandle<asset::PhysicsMaterialAsset> handle)
{
    const std::string absolute = asset::AssetManager::ResolveAssetPath(path);
    auto& pending = DataAssetState().pendingPhysics[absolute];
    pending.lastDrawFrame = DataAssetFrame();
    pending.attempted = false;
    AssetDirtyRegistry::Register(absolute, path, "PHYSMAT", [absolute, handle] {
        auto& state = DataAssetState();
        if (auto found = state.pendingPhysics.find(absolute); found != state.pendingPhysics.end()) {
            found->second.attempted = true;
        }
        const auto* material = asset::AssetManager::Get<asset::PhysicsMaterialAsset>(handle);
        if (!material || !asset::SavePhysicsMaterialAssetToFile(absolute, *material)) {
            state.physicsFailures.insert(absolute);
            return false;
        }
        state.pendingPhysics.erase(absolute);
        state.physicsFailures.erase(absolute);
        state.refreshRequested = true;
        return true;
    });
}

void PushDataAssetCommand(EditorContext& ctx, const std::string& path,
                         const std::string& before, const std::string& after)
{
    auto& undo = DataAssetState().undo;
    if (!ctx.undoStack) {
        return;
    }
    if (after.empty()) {
        if (undo.deferredBefore.empty() && !before.empty()) {
            undo.deferredBefore = before;
        }
        return;
    }
    // 空 name の追加から有効入力までを、復元できる snapshot 2 枚の 1 操作として記録する。
    const std::string validBefore = undo.deferredBefore.empty() ? before : undo.deferredBefore;
    undo.deferredBefore.clear();
    if (validBefore.empty() || validBefore == after) {
        return;
    }
    // Undo の寿命は Inspector/context より長いことがあるため、安定した path と値だけを所有する。
    auto apply = [path](const std::string& snapshot) {
        if (!asset::DataAssetRegistry::RestoreSnapshot(path, snapshot)) {
            return;
        }
        (void)SaveDataAsset(path);
    };
    ctx.undoStack->Push(std::make_unique<LambdaCommand>(
        "Edit Data Asset", [apply, after] { apply(after); },
        [apply, validBefore] { apply(validBefore); }));
}

void FinishDataAssetUndo(EditorContext& ctx)
{
    auto& state = DataAssetState();
    auto& undo = state.undo;
    // SaveAll 成功後も Undo は確定するが、未保存 queue が明示 Discard された操作は捨てる。
    const bool discarded = state.pending.contains(undo.path) && !AssetDirtyRegistry::IsDirty(undo.path);
    if (CanRecordEditorUndo(ctx) && !discarded
        && ((undo.active && undo.changed) || !undo.deferredBefore.empty()))
        PushDataAssetCommand(ctx, undo.path, undo.before,
                             asset::DataAssetRegistry::Snapshot(undo.path));
    undo = {};
}

} // namespace inspector_asset

using namespace inspector_asset;

void InspectorPanel::QueueDataAssetSave(const std::string& path)
{
    if (path.empty()) {
        return;
    }
    const std::string absolute = asset::AssetManager::ResolveAssetPath(path);
    auto& pending = DataAssetState().pending[absolute];
    pending.lastDrawFrame = DataAssetFrame();
    pending.attempted = false;
    AssetDirtyRegistry::Register(absolute, path, "DATA", [absolute] {
        return SaveQueuedDataAsset(absolute);
    });
}

void InspectorPanel::FlushPendingDataAssetSaves(EditorContext& ctx)
{
    SynchronizeDataAssetProject(ctx);
    auto& state = DataAssetState();
    const int frame = DataAssetFrame();
    if (!CanRecordEditorUndo(ctx)) {
        state.undo = {};
    } else if (state.undo.lastDrawFrame != frame) {
        FinishDataAssetUndo(ctx);
    }

    std::vector<std::string> ready;
    for (auto it = state.pending.begin(); it != state.pending.end();) {
        // DiscardAll/明示保存の後に旧 queue が保存を再開しない。
        if (!AssetDirtyRegistry::IsDirty(it->first)) {
            state.saveFailures.erase(it->first);
            it = state.pending.erase(it);
            continue;
        }
        if (!it->second.attempted
            && (it->second.lastDrawFrame != frame || !GImGui || !ImGui::IsAnyItemActive())) {
            ready.push_back(it->first);
        }
        ++it;
    }
    for (auto it = state.pendingPhysics.begin(); it != state.pendingPhysics.end();) {
        if (!AssetDirtyRegistry::IsDirty(it->first)) {
            state.physicsFailures.erase(it->first);
            (void)asset::AssetManager::ReloadPath(it->first);
            it = state.pendingPhysics.erase(it);
            continue;
        }
        if (!it->second.attempted
            && (it->second.lastDrawFrame != frame || !GImGui || !ImGui::IsAnyItemActive())) {
            ready.push_back(it->first);
        }
        ++it;
    }
    for (const auto& path : ready) {
        (void)AssetDirtyRegistry::Save(path);
    }
    if (state.refreshRequested) {
        ctx.requests.Post(request::RefreshAssetBrowser{});
        state.refreshRequested = false;
    }
}

void InspectorPanel::ResetPendingDataAssetSaves()
{
    CloseManagedDataAssetEditorDocuments();
    DataAssetState() = {};
}

} // namespace fbzz::editor
