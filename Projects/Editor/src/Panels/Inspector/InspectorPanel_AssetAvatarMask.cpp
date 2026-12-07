/// @file    InspectorPanel_AssetAvatarMask.cpp
/// @brief   .mask アセット用 Inspector の描画。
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

void InspectorPanel::DrawAvatarMaskAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    // Avatar Mask (.mask)
    // 上半身だけ / 下半身だけの制御はこのアセットが入口。ボーンパスを手書きさせず、
    // Humanoid プリセットで一括生成し、必要なら個別に weight と blendDepth を詰める。
    ImGui::TextDisabled("Type: Avatar Mask");
    ImGui::Spacing();

    auto& maskDraft = inspectorState.mask.draft;
    auto& maskDiscardEpoch = inspectorState.mask.discardEpoch;
    auto& s_maskPath = inspectorState.mask.path;
    auto& s_maskAnchorNode = inspectorState.mask.anchorNode;
    auto& s_maskSelectedPath = inspectorState.mask.selectedPath;
    auto& s_maskAnchorSourcePath = inspectorState.mask.anchorSourcePath;
    auto& s_maskPresetPath = inspectorState.mask.presetPath;
    auto& s_maskPresetMessage = inspectorState.mask.presetMessage;
    auto& s_maskWriteTime = inspectorState.mask.writeTime;
    std::error_code maskTimeError;
    const auto currentMaskWriteTime = std::filesystem::last_write_time(absPath, maskTimeError);
    const bool maskExternallyUpdated = !maskTimeError
        && currentMaskWriteTime != s_maskWriteTime
        && !AssetDirtyRegistry::IsDirty(absPath);
    bool maskReloaded = false;
    if (!maskDraft || s_maskPath != absPath || maskExternallyUpdated
        || maskDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        s_maskPath = absPath;
        s_maskAnchorNode = -1;
        s_maskSelectedPath.clear();
        ClearAnimationMaskPreviewSelection();
        maskDraft = AssetDirtyRegistry::FindDraft<asset::AvatarMaskAsset>(absPath);
        if (!maskDraft) {
            maskDraft = std::make_shared<asset::AvatarMaskAsset>();
            if (!asset::LoadAvatarMaskAsset(absPath, *maskDraft)) {
                maskDraft->name = util::FileSystem::GetFilename(absPath);
            }
        }
        s_maskWriteTime = currentMaskWriteTime;
        maskDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
        maskReloaded = true;
    }
    auto& s_mask = *maskDraft;
    std::string previewSelectionPath;
    if (ConsumeAnimationMaskPreviewSelection(previewSelectionPath)) {
        s_maskSelectedPath = std::move(previewSelectionPath);
    }
    bool maskDirty = false;

    // .mask も他の Inspector アセットと同じく、1 回のウィジェット操作を 1 件の Undo
    // コマンドとして記録する。毎フレーム積むと Weight 入力中に中間値が大量に残り、
    // Apply 前の編集を Undo/Redo したとき表示と保存先が食い違う。
    auto& s_maskUndo = inspectorState.mask.undo;
    if (maskReloaded) {
        s_maskUndo = {};
    }
    const bool canRecordMaskUndo = CanRecordEditorUndo(ctx);
    const asset::AvatarMaskAsset maskBeforeDraw = s_mask;
    const ImGuiID maskActiveBefore = ImGui::GetActiveID();
    const asset::Model* maskModel = s_mask.skeletonSourcePath.empty()
        ? nullptr : asset::AssetManager::LoadAndGet<asset::Model>(s_mask.skeletonSourcePath);
    const asset::Skeleton* maskSkeleton =
        (maskModel && maskModel->skeleton) ? maskModel->skeleton.get() : nullptr;
    if (s_maskAnchorSourcePath != s_mask.skeletonSourcePath) {
        s_maskAnchorSourcePath = s_mask.skeletonSourcePath;
        s_maskAnchorNode = -1;
    }
    const auto sourceSignature = [](const std::string& sourcePath) {
        if (sourcePath.empty()) {
            return std::string{};
        }
        const std::string resolved = asset::AssetManager::ResolveAssetPath(sourcePath);
        if (resolved.empty()) {
            return std::string{};
        }
        std::error_code error;
        const std::filesystem::path path = util::FileSystem::PathFromUtf8(resolved);
        if (!std::filesystem::exists(path, error) || error) {
            return std::string{};
        }
        const auto writeTime = std::filesystem::last_write_time(path, error);
        if (error) {
            return std::string{};
        }
        const uintmax_t fileSize = std::filesystem::file_size(path, error);
        if (error) {
            return std::string{};
        }
        return std::to_string(writeTime.time_since_epoch().count()) +
               ":" + std::to_string(fileSize);
    };
    const std::string currentSourceSignature = sourceSignature(s_mask.skeletonSourcePath);
    const bool sourceSignatureMissing =
        !s_mask.skeletonSourcePath.empty() && s_mask.skeletonSourceSignature.empty();
    const bool sourceChanged =
        !sourceSignatureMissing && !currentSourceSignature.empty() &&
        currentSourceSignature != s_mask.skeletonSourceSignature;
    const auto prepareMaskForSave = [&]() {
        // UI で skeletonSourcePath 自体が変更された場合も、描画開始時の古い署名を
        // 保存しないように、その時点のパスから再計算する。
        // 重複した Bone パスは Advanced Rules の直接編集で発生し得るため、保存前に
        // 正規化して「削除したのに同じルールが残る」状態も防ぐ。
        asset::CompressAvatarMaskEntries(s_mask);
        s_mask.skeletonSourceSignature = sourceSignature(s_mask.skeletonSourcePath);
    };

    enum class MaskRuleState { Inherit, Include, Exclude, Mixed };

    const auto findEntry = [&](std::string_view path) -> asset::AvatarMaskEntry* {
        for (auto& entry : s_mask.entries)
            if (entry.bonePath == path) {
                return &entry;
            }
        return nullptr;
    };
    const auto findEntryIndex = [&](std::string_view path) -> int {
        for (int i = 0; i < static_cast<int>(s_mask.entries.size()); ++i)
            if (s_mask.entries[static_cast<size_t>(i)].bonePath == path) {
                return i;
            }
        return -1;
    };
    const auto ruleState = [&](std::string_view path) {
        const auto* entry = findEntry(path);
        if (!entry) {
            return MaskRuleState::Inherit;
        }
        return entry->weight > 0.001f ? MaskRuleState::Include : MaskRuleState::Exclude;
    };
    const auto setRule = [&](std::string path, MaskRuleState state, float weight = 1.0f) {
        const int index = findEntryIndex(path);
        if (state == MaskRuleState::Inherit) {
            if (index >= 0) {
                s_mask.entries.erase(s_mask.entries.begin() + index);
            }
            return;
        }
        weight = std::isfinite(weight) ? std::clamp(weight, 0.0f, 1.0f) : 0.0f;
        if (index < 0) {
            asset::AvatarMaskEntry entry;
            entry.bonePath = std::move(path);
            entry.weight = weight;
            entry.includeChildren = true;
            s_mask.entries.push_back(std::move(entry));
            return;
        }
        auto& entry = s_mask.entries[static_cast<size_t>(index)];
        entry.weight = weight;
        entry.includeChildren = true;
    };
    const auto cycleState = [](MaskRuleState state) {
        switch (state) {
        case MaskRuleState::Inherit: return MaskRuleState::Include;
        case MaskRuleState::Include: return MaskRuleState::Exclude;
        case MaskRuleState::Exclude: return MaskRuleState::Inherit;
        case MaskRuleState::Mixed: return MaskRuleState::Include;
        }
        return MaskRuleState::Inherit;
    };
    const auto nodePath = [&](int nodeIndex) {
        return asset::BuildSkeletonNodePath(*maskSkeleton, nodeIndex);
    };
    const auto setNodeRule = [&](int nodeIndex, MaskRuleState state) {
        if (!maskSkeleton) {
            return;
        }
        const std::string path = nodePath(nodeIndex);
        if (path.empty()) {
            return;
        }
        setRule(path, state);
    };
    const auto clearBranchEntries = [&](int nodeIndex) {
        if (!maskSkeleton) {
            return;
        }
        const std::string rootPath = nodePath(nodeIndex);
        if (rootPath.empty()) {
            return;
        }
        s_mask.entries.erase(
            std::remove_if(s_mask.entries.begin(), s_mask.entries.end(),
                [&rootPath](const asset::AvatarMaskEntry& entry) {
                    if (entry.bonePath == rootPath) {
                        return true;
                    }
                    return entry.bonePath.size() > rootPath.size()
                        && entry.bonePath.compare(0, rootPath.size(), rootPath) == 0
                        && entry.bonePath[rootPath.size()] == '/';
                }),
            s_mask.entries.end());
    };
    const auto applyBranchRule = [&](int nodeIndex, MaskRuleState state) {
        // いったん配下の明示ルールを消してから親へ設定する。Include 済みの親に子の Exclude が
        // 残ると表示が Mixed のままになり、Include → Exclude → Inherit の循環が成立しない。
        clearBranchEntries(nodeIndex);
        if (state != MaskRuleState::Inherit) {
            setNodeRule(nodeIndex, state);
        }
    };
    const auto lowerCopy = [](std::string value) {
        return util::StringUtils::ToLower(value);
    };
    const auto addNameRule = [&](const std::string& name) {
        if (!maskSkeleton) {
            setRule(name, MaskRuleState::Include);
            return;
        }
        for (int i = 0; i < static_cast<int>(maskSkeleton->nodes.size()); ++i) {
            const auto& node = maskSkeleton->nodes[static_cast<size_t>(i)];
            if (lowerCopy(node.name) == lowerCopy(name)) {
                setNodeRule(i, MaskRuleState::Include);
                return;
            }
        }
        setRule(name, MaskRuleState::Include);
    };
    const auto addBodyPartRules = [&](asset::HumanoidBodyPart part) {
        bool added = false;
        if (maskSkeleton) {
            for (int i = 0; i < static_cast<int>(maskSkeleton->nodes.size()); ++i) {
                const auto& node = maskSkeleton->nodes[static_cast<size_t>(i)];
                if (!asset::BoneNameMatchesBodyPart(node.name, part)) {
                    continue;
                }
                setNodeRule(i, MaskRuleState::Include);
                added = true;
            }
        }
        if (!added) {
            const auto& patterns = asset::HumanoidBonePatterns(part);
            setRule(patterns.empty() ? asset::HumanoidBodyPartName(part) : patterns.front(),
                    MaskRuleState::Include);
        }
    };
    const auto replaceWithPreset = [&](const char* preset) {
        s_mask.entries.clear();
        s_mask.defaultInclude = false;
        if (std::strcmp(preset, "Upper Body") == 0) {
            addNameRule("Spine");
            addBodyPartRules(asset::HumanoidBodyPart::Head);
            addBodyPartRules(asset::HumanoidBodyPart::LeftArm);
            addBodyPartRules(asset::HumanoidBodyPart::RightArm);
            addBodyPartRules(asset::HumanoidBodyPart::LeftHand);
            addBodyPartRules(asset::HumanoidBodyPart::RightHand);
        } else if (std::strcmp(preset, "Lower Body") == 0) {
            addNameRule("Hips");
            addBodyPartRules(asset::HumanoidBodyPart::LeftLeg);
            addBodyPartRules(asset::HumanoidBodyPart::RightLeg);
        } else if (std::strcmp(preset, "Arms Only") == 0) {
            addBodyPartRules(asset::HumanoidBodyPart::LeftArm);
            addBodyPartRules(asset::HumanoidBodyPart::RightArm);
        } else if (std::strcmp(preset, "Hands Only") == 0) {
            addBodyPartRules(asset::HumanoidBodyPart::LeftHand);
            addBodyPartRules(asset::HumanoidBodyPart::RightHand);
        } else if (std::strcmp(preset, "Facial") == 0) {
            addBodyPartRules(asset::HumanoidBodyPart::Head);
        } else if (std::strcmp(preset, "Root Motion Only") == 0) {
            addBodyPartRules(asset::HumanoidBodyPart::Root);
        }
        asset::CompressAvatarMaskEntries(s_mask);
        maskDirty = true;
    };
    const auto mirrorPath = [](std::string path) {
        const auto replaceAll = [](std::string& value,
                                    std::string_view from,
                                    std::string_view to) {
            size_t position = 0;
            while ((position = value.find(from, position)) != std::string::npos) {
                value.replace(position, from.size(), to);
                position += to.size();
            }
        };
        replaceAll(path, "Left", "__FBZZ_RIGHT__");
        replaceAll(path, "Right", "Left");
        replaceAll(path, "__FBZZ_RIGHT__", "Right");
        replaceAll(path, "left", "__fbzz_right__");
        replaceAll(path, "right", "left");
        replaceAll(path, "__fbzz_right__", "right");
        replaceAll(path, "_L", "__FBZZ_R__");
        replaceAll(path, "_R", "_L");
        replaceAll(path, "__FBZZ_R__", "_R");
        replaceAll(path, "_l", "__fbzz_r__");
        replaceAll(path, "_r", "_l");
        replaceAll(path, "__fbzz_r__", "_r");
        replaceAll(path, "L_", "__FBZZ_R_PREFIX__");
        replaceAll(path, "R_", "L_");
        replaceAll(path, "__FBZZ_R_PREFIX__", "R_");
        replaceAll(path, "l_", "__fbzz_r_prefix__");
        replaceAll(path, "r_", "l_");
        replaceAll(path, "__fbzz_r_prefix__", "r_");
        return path;
    };
    const auto mirrorMask = [&]() {
        std::vector<asset::AvatarMaskEntry> mirrored;
        mirrored.reserve(s_mask.entries.size());
        for (const auto& entry : s_mask.entries) {
            auto copy = entry;
            copy.bonePath = mirrorPath(copy.bonePath);
            mirrored.push_back(std::move(copy));
        }
        s_mask.entries = std::move(mirrored);
        asset::CompressAvatarMaskEntries(s_mask);
        maskDirty = true;
    };

    ImGui::SeparatorText("Mask");
    // defaultInclude を切り替えると「列挙したボーンだけ有効」と「列挙したボーンだけ無効」が
    // 反転する。上半身マスクは前者、指だけ抜くマスクは後者が書きやすい。
    if (property::Checkbox("Default Include (未列挙のボーンも有効にする)", &s_mask.defaultInclude)) {
        maskDirty = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(
            "OFF: 下の一覧に無いボーンは weight 0 (上半身だけ有効、などに使う)\n"
            "ON : 下の一覧に無いボーンは weight 1 (指だけ除外、などに使う)");
    }

    // Humanoid プリセット
    // FBX を指定すると同じスケルトンをツリーで編集できる。AssetPathField は
    // ピッカー・拡張子検証・Asset Browser からの D&D を共通で提供する。
    ImGui::SeparatorText("Skeleton Source");
    if (property::AssetPathField("Skeleton Source", s_mask.skeletonSourcePath,
                                 ".fbx,.obj,.gltf,.glb", ctx.projectRoot)) {
        s_mask.skeletonSourceSignature.clear();
        maskDirty = true;
    }
    if (sourceChanged) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           "元FBXが変更されています。ボーン構成とマスクルールを確認してください。");
        ImGui::SameLine();
        if (ImGui::SmallButton("Accept Current FBX")) {
            s_mask.skeletonSourceSignature = currentSourceSignature;
            maskDirty = true;
        }
    } else if (sourceSignatureMissing && !s_mask.skeletonSourcePath.empty()) {
        ImGui::TextDisabled("FBX変更検知の基準は未保存です。Applyで現在のFBXを基準にします。");
    }

    ImGui::TextDisabled("FBXを指定すると階層ツリーが表示されます。ツリーのボーンをドラッグして範囲へ追加できます。");
    ImGui::SeparatorText("Presets");
    constexpr const char* kPresets[] = {
        "Upper Body", "Lower Body", "Arms Only", "Hands Only", "Facial", "Root Motion Only" };
    for (int i = 0; i < static_cast<int>(std::size(kPresets)); ++i) {
        if (i > 0) {
            ImGui::SameLine();
        }
        if (ImGui::Button(kPresets[i])) {
            replaceWithPreset(kPresets[i]);
        }
    }

    ImGui::SeparatorText("Saved Presets");
    property::AssetPathField("Preset File", s_maskPresetPath,
                            ".maskpreset,.mask", ctx.projectRoot);
    ImGui::SameLine();
    if (ImGui::Button("Load Preset") && !s_maskPresetPath.empty()) {
        asset::AvatarMaskAsset loadedPreset;
        const std::string presetLoadPath = asset::AssetManager::ResolveAssetPath(s_maskPresetPath);
        if (asset::LoadAvatarMaskAsset(
                presetLoadPath.empty() ? s_maskPresetPath : presetLoadPath, loadedPreset)) {
            const std::string currentSource = s_mask.skeletonSourcePath;
            const std::string currentSignature = currentSourceSignature;
            s_mask = std::move(loadedPreset);
            if (!currentSource.empty()) {
                s_mask.skeletonSourcePath = currentSource;
                s_mask.skeletonSourceSignature = currentSignature;
            }
            s_maskPresetMessage = "Preset loaded";
            maskDirty = true;
        } else {
            s_maskPresetMessage = "Preset load failed";
        }
    }
    if (!s_maskPresetMessage.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", s_maskPresetMessage.c_str());
    }

    ImGui::SeparatorText("Body Parts");
    for (int p = 0; p < static_cast<int>(asset::HumanoidBodyPart::Count); ++p) {
        const auto part = static_cast<asset::HumanoidBodyPart>(p);
        ImGui::PushID(p);
        if (ImGui::SmallButton("+")) {
            addBodyPartRules(part);
            asset::CompressAvatarMaskEntries(s_mask);
            maskDirty = true;
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("-")) {
            const auto& patterns = asset::HumanoidBonePatterns(part);
            setRule(patterns.empty() ? asset::HumanoidBodyPartName(part) : patterns.front(),
                    MaskRuleState::Exclude, 0.0f);
            maskDirty = true;
        }
        ImGui::SameLine();
        ImGui::TextUnformatted(asset::HumanoidBodyPartName(part));
        ImGui::PopID();
        if (p % 2 == 0 && p + 1 < static_cast<int>(asset::HumanoidBodyPart::Count)) {
            ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.5f);
        }
    }

    ImGui::Spacing();
    if (ImGui::Button("Mirror Left / Right")) {
        mirrorMask();
    }
    ImGui::SameLine();
    if (ImGui::Button("All Include")) {
        s_mask.defaultInclude = true;
        maskDirty = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("All Exclude")) {
        s_mask.defaultInclude = false;
        s_mask.entries.clear();
        maskDirty = true;
    }

    // エントリ一覧
    ImGui::SeparatorText("Hierarchy");
    auto drawDropZone = [&](const char* label, MaskRuleState state) {
        ImGui::Button(label, { ImGui::GetContentRegionAvail().x, 30.0f });
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload =
                    ImGui::AcceptDragDropPayload("FBZZ_MASK_BONE_PATH")) {
                const size_t size = payload->DataSize > 0
                    ? static_cast<size_t>(payload->DataSize - 1) : 0;
                setRule(std::string(static_cast<const char*>(payload->Data), size), state);
                maskDirty = true;
            }
            ImGui::EndDragDropTarget();
        }
    };
    drawDropZone("Drop bone here to Include", MaskRuleState::Include);
    drawDropZone("Drop bone here to Exclude", MaskRuleState::Exclude);

    if (maskSkeleton) {
        auto& s_maskSearch = inspectorState.mask.search;
        auto& s_maskChangedOnly = inspectorState.mask.changedOnly;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
        ImGui::InputTextWithHint("##mask_search", "Search bone name or path",
                                 s_maskSearch, sizeof(s_maskSearch));
        ImGui::SameLine();
        ImGui::Checkbox("Changed only", &s_maskChangedOnly);

        std::vector<int> flattenedNodes;
        std::vector<bool> visited(maskSkeleton->nodes.size(), false);
        const std::function<void(int)> collectNodes = [&](int nodeIndex) {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(maskSkeleton->nodes.size())
                || visited[static_cast<size_t>(nodeIndex)]) {
                return;
            }
            visited[static_cast<size_t>(nodeIndex)] = true;
            flattenedNodes.push_back(nodeIndex);
            for (const int child : maskSkeleton->nodes[static_cast<size_t>(nodeIndex)].children) {
                collectNodes(child);
            }
        };
        for (int i = 0; i < static_cast<int>(maskSkeleton->nodes.size()); ++i)
            if (maskSkeleton->nodes[static_cast<size_t>(i)].parentIndex < 0) {
                collectNodes(i);
            }
        for (int i = 0; i < static_cast<int>(maskSkeleton->nodes.size()); ++i) {
            collectNodes(i);
        }

        int missingRuleCount = 0;
        for (const auto& entry : s_mask.entries) {
            if (entry.bonePath.find('/') == std::string::npos) {
                continue;
            }
            const bool found = std::any_of(flattenedNodes.begin(), flattenedNodes.end(),
                [&](int nodeIndex) {
                    return nodePath(nodeIndex) == entry.bonePath;
                });
            if (!found) {
                ++missingRuleCount;
            }
        }
        if (sourceChanged && missingRuleCount > 0) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                               "%d mask rule(s) no longer exist in this FBX.", missingRuleCount);
        }

        const auto ruleLabel = [](MaskRuleState state) {
            switch (state) {
            case MaskRuleState::Include: return "✓";
            case MaskRuleState::Exclude: return "×";
            case MaskRuleState::Mixed: return "~";
            case MaskRuleState::Inherit: return "－";
            }
            return "－";
        };
        const auto ruleName = [](MaskRuleState state) {
            switch (state) {
            case MaskRuleState::Include: return "Included";
            case MaskRuleState::Exclude: return "Excluded";
            case MaskRuleState::Mixed: return "Mixed";
            case MaskRuleState::Inherit: return "Inherited";
            }
            return "Inherited";
        };
        const auto mixColor = [](ImVec4 a, ImVec4 b, float amount) {
            const float t = std::clamp(amount, 0.0f, 1.0f);
            return ImVec4(
                a.x + (b.x - a.x) * t,
                a.y + (b.y - a.y) * t,
                a.z + (b.z - a.z) * t,
                a.w + (b.w - a.w) * t);
        };
        const auto weightColor = [&](float weight) {
            // 0.0 = 危険色、0.5 = 注意色、1.0 = 有効色の信号機配色にする。薄い灰色だと
            // 「除外」と「未設定」を見分けにくく、メッシュ Preview の色とも対応しなかった。
            if (weight < 0.5f) {
                return mixColor(EditorTheme::Color(ThemeColor::Danger),
                                EditorTheme::Color(ThemeColor::Warning), weight * 2.0f);
            }
            return mixColor(EditorTheme::Color(ThemeColor::Warning),
                            EditorTheme::Color(ThemeColor::Success),
                            (weight - 0.5f) * 2.0f);
        };
        const auto stateColor = [&](MaskRuleState state, float effectiveWeight) {
            switch (state) {
            case MaskRuleState::Include:
                return EditorTheme::Color(ThemeColor::Success);
            case MaskRuleState::Exclude:
                return EditorTheme::Color(ThemeColor::Danger);
            case MaskRuleState::Mixed:
                return EditorTheme::Color(ThemeColor::Warning);
            case MaskRuleState::Inherit:
                // 親の Include を継承して効いているノードは青、未適用はミュート。
                return effectiveWeight > 0.001f
                    ? EditorTheme::Color(ThemeColor::Accent)
                    : EditorTheme::Color(ThemeColor::TextMuted);
            }
            return EditorTheme::Color(ThemeColor::TextMuted);
        };
        const std::string searchText = lowerCopy(s_maskSearch);
        const std::function<bool(int)> nodeVisible = [&](int nodeIndex) {
            if (nodeIndex < 0 || nodeIndex >= static_cast<int>(maskSkeleton->nodes.size())) {
                return false;
            }
            const auto& node = maskSkeleton->nodes[static_cast<size_t>(nodeIndex)];
            const std::string path = nodePath(nodeIndex);
            const std::string lowerName = lowerCopy(node.name);
            const bool matchesSearch = searchText.empty()
                || lowerName.find(searchText) != std::string::npos
                || lowerCopy(path).find(searchText) != std::string::npos;
            const bool isChanged = ruleState(path) != MaskRuleState::Inherit;
            if ((matchesSearch && (!s_maskChangedOnly || isChanged))) {
                return true;
            }
            return std::any_of(node.children.begin(), node.children.end(), [&](const int child) {
                return nodeVisible(child);
            });
        };
        struct BranchWeightFlags {
            bool hasIncluded = false;
            bool hasExcluded = false;
        };
        std::vector<BranchWeightFlags> branchWeightCache(maskSkeleton->nodes.size());
        std::vector<bool> branchWeightCached(maskSkeleton->nodes.size(), false);
        const std::function<BranchWeightFlags(int)> collectBranchWeights =
            [&](int nodeIndex) {
                BranchWeightFlags result;
                if (nodeIndex < 0 || nodeIndex >= static_cast<int>(maskSkeleton->nodes.size())) {
                    return result;
                }
                if (branchWeightCached[static_cast<size_t>(nodeIndex)]) {
                    return branchWeightCache[static_cast<size_t>(nodeIndex)];
                }
                const auto& branchNode = maskSkeleton->nodes[static_cast<size_t>(nodeIndex)];
                const std::string branchPath = nodePath(nodeIndex);
                const float branchWeight = asset::EvaluateAvatarMaskWeight(
                    s_mask, branchPath, branchNode.name);
                result.hasIncluded = branchWeight > 0.001f;
                result.hasExcluded = !result.hasIncluded;
                for (const int child : branchNode.children) {
                    const BranchWeightFlags childFlags = collectBranchWeights(child);
                    result.hasIncluded = result.hasIncluded || childFlags.hasIncluded;
                    result.hasExcluded = result.hasExcluded || childFlags.hasExcluded;
                }
                branchWeightCache[static_cast<size_t>(nodeIndex)] = result;
                branchWeightCached[static_cast<size_t>(nodeIndex)] = true;
                return result;
            };
        const auto displayState = [&](int nodeIndex) {
            const BranchWeightFlags branch = collectBranchWeights(nodeIndex);
            if (branch.hasIncluded && branch.hasExcluded) {
                return MaskRuleState::Mixed;
            }
            return ruleState(nodePath(nodeIndex));
        };
        const auto nextRule = [&](MaskRuleState state, int nodeIndex) {
            const MaskRuleState next = cycleState(state);
            if (ImGui::GetIO().KeyShift && s_maskAnchorNode >= 0) {
                const auto anchor = std::find(flattenedNodes.begin(), flattenedNodes.end(),
                                              s_maskAnchorNode);
                const auto current = std::find(flattenedNodes.begin(), flattenedNodes.end(),
                                               nodeIndex);
                if (anchor != flattenedNodes.end() && current != flattenedNodes.end()) {
                    const auto first = std::min(anchor, current);
                    const auto last = std::max(anchor, current);
                    for (auto it = first; it != last + 1; ++it) {
                        setNodeRule(*it, next);
                    }
                    return;
                }
            }
            applyBranchRule(nodeIndex, next);
        };
        const std::function<void(int, int)> drawNode = [&](int nodeIndex, int depth) {
            if (!nodeVisible(nodeIndex)) {
                return;
            }
            const auto& node = maskSkeleton->nodes[static_cast<size_t>(nodeIndex)];
            const std::string path = nodePath(nodeIndex);
            const MaskRuleState state = displayState(nodeIndex);
            const float effectiveWeight =
                asset::EvaluateAvatarMaskWeight(s_mask, path, node.name);
            const std::string lowerPath = lowerCopy(path);
            const bool matchesSearch = !searchText.empty()
                && (lowerCopy(node.name).find(searchText) != std::string::npos
                    || lowerPath.find(searchText) != std::string::npos);
            // SpanAvailWidth はテーブルの固定操作列まで TreeNode の矩形に含めるため、
            // 長いノード名が Weight 入力欄の上へ描画される。ノード列のクリップに任せる。
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow;
            if (node.children.empty()) {
                flags |= ImGuiTreeNodeFlags_Leaf;
            }
            if (!searchText.empty() || s_maskChangedOnly) {
                flags |= ImGuiTreeNodeFlags_DefaultOpen;
            }
            if (matchesSearch || s_maskSelectedPath == path) {
                flags |= ImGuiTreeNodeFlags_Selected;
            }
            // TreePush はテーブル全体の横幅を狭めて固定操作列へ侵入するため使わず、
            // Bone 列の中だけへ深さを描画する。これで深い階層でも Weight 列を守る。
            flags |= ImGuiTreeNodeFlags_NoTreePushOnOpen;

            const ImVec4 nodeColor = stateColor(state, effectiveWeight);
            bool open = false;
            bool clicked = false;
            ImGui::PushID(path.c_str());
            if (ImGui::BeginTable("##mask_node_row", 4,
                                  ImGuiTableFlags_SizingStretchProp |
                                  ImGuiTableFlags_NoSavedSettings)) {
                ImGui::TableSetupColumn("##mask_node_label", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("##mask_node_state",
                                        ImGuiTableColumnFlags_WidthFixed, 38.0f);
                ImGui::TableSetupColumn("##mask_node_weight",
                                         ImGuiTableColumnFlags_WidthFixed, 104.0f);
                ImGui::TableSetupColumn("##mask_node_state_name",
                                         ImGuiTableColumnFlags_WidthFixed, 96.0f);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                const float rowStartX = ImGui::GetCursorPosX();
                ImGui::SetCursorPosX(rowStartX +
                                     depth * ImGui::GetStyle().IndentSpacing);
                ImGui::PushStyleColor(ImGuiCol_Text, nodeColor);
                open = ImGui::TreeNodeEx(path.c_str(), flags, "%s", node.name.c_str());
                ImGui::PopStyleColor();
                clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
                if (ImGui::BeginPopupContextItem()) {
                    if (ImGui::MenuItem("Include branch")) {
                        applyBranchRule(nodeIndex, MaskRuleState::Include);
                        maskDirty = true;
                    }
                    if (ImGui::MenuItem("Exclude branch")) {
                        applyBranchRule(nodeIndex, MaskRuleState::Exclude);
                        maskDirty = true;
                    }
                    if (ImGui::MenuItem("Reset branch")) {
                        applyBranchRule(nodeIndex, MaskRuleState::Inherit);
                        maskDirty = true;
                    }
                    ImGui::Separator();
                    ImGui::TextDisabled("Path: %s", path.c_str());
                    ImGui::EndPopup();
                }

                ImGui::TableNextColumn();
                ImVec4 statusButtonColor = nodeColor;
                statusButtonColor.w = 0.22f;
                ImVec4 statusButtonHover = nodeColor;
                statusButtonHover.w = 0.38f;
                ImVec4 statusButtonActive = nodeColor;
                statusButtonActive.w = 0.55f;
                ImGui::PushStyleColor(ImGuiCol_Button, statusButtonColor);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, statusButtonHover);
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, statusButtonActive);
                if (ImGui::Button(ruleLabel(state), ImVec2(-FLT_MIN, 0.0f))) {
                    nextRule(state, nodeIndex);
                    s_maskAnchorNode = nodeIndex;
                    maskDirty = true;
                }
                ImGui::PopStyleColor(3);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("%s\n%s", ruleName(state), path.c_str());
                }

                ImGui::TableNextColumn();
                float editedWeight = effectiveWeight;
                ImGui::PushStyleColor(ImGuiCol_Text, weightColor(effectiveWeight));
                ImGui::SetNextItemWidth(-FLT_MIN);
                const bool weightEdited = ImGui::InputFloat(
                    "##weight", &editedWeight, 0.01f, 0.1f, "%.2f");
                if (weightEdited) {
                    // ImGui の直接入力・ステップ操作・貼り付けのどの経路でも、
                    // NaN や上限超過を .mask へ渡さず 0..1 に確定させる。
                    editedWeight = std::isfinite(editedWeight)
                        ? std::clamp(editedWeight, 0.0f, 1.0f)
                        : effectiveWeight;
                    setRule(path,
                            editedWeight > 0.001f
                                ? MaskRuleState::Include : MaskRuleState::Exclude,
                            editedWeight);
                    maskDirty = true;
                    s_maskSelectedPath = path;
                    SetAnimationMaskPreviewSelection(path);
                }
                ImGui::PopStyleColor();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    ImGui::SetTooltip("Weight を直接入力 (0.00〜1.00)\nInherited の値を変更すると明示ルールを作成");
                }

                ImGui::TableNextColumn();
                ImGui::TextColored(nodeColor, "%s", ruleName(state));
                // 同じ骨に複数エントリが当たると、勝つのは specificity が最大の 1 件だけ。
                // 残りは一度も効かないまま .mask に残り続けるため、ここで見えるようにする。
                if (const auto matches =
                        asset::MatchAvatarMaskEntries(s_mask, path, node.name);
                    matches.size() > 1) {
                    ImGui::SameLine(0.0f, 6.0f);
                    ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                                       "x%d", static_cast<int>(matches.size()));
                    if (ImGui::IsItemHovered()) {
                        std::string tooltip = std::to_string(matches.size())
                            + " 件のエントリが一致します (上が勝ち):";
                        for (std::size_t m = 0; m < matches.size(); ++m) {
                            const auto& match = matches[m];
                            const auto& matched =
                                s_mask.entries[static_cast<size_t>(match.entryIndex)];
                            char line[320];
                            std::snprintf(line, sizeof(line),
                                "\n%s %s  w %.2f depth %d  → %.2f",
                                m == 0 ? "->" : "  ",
                                matched.bonePath.c_str(), matched.weight,
                                matched.blendDepth, match.weight);
                            tooltip += line;
                        }
                        if (matches.size() > 1) {
                            tooltip += "\n\n勝たないエントリは一度も効きません。";
                        }
                        ImGui::SetTooltip("%s", tooltip.c_str());
                    }
                }
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("FBZZ_MASK_BONE_PATH",
                                              path.c_str(), path.size() + 1);
                    ImGui::TextUnformatted(path.c_str());
                    ImGui::EndDragDropSource();
                }
                ImGui::EndTable();
            }
            if (open) {
                for (const int child : node.children) {
                    drawNode(child, depth + 1);
                }
            }
            ImGui::PopID();
            if (clicked) {
                s_maskSelectedPath = path;
                SetAnimationMaskPreviewSelection(path);
            }
        };

        // 1 本も拾えていないマスクは、レイヤーへ割り当てても何も動かさない。
        // 「設定はしてあるのに効かない」は画面から判別できないので、ここで名指しする。
        if (!s_mask.entries.empty() && !s_mask.defaultInclude &&
            maskaudit::CountMaskedBones(*maskSkeleton, s_mask) == 0) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger),
                "このマスクはスケルトンのどのボーンにも一致しません。"
                "割り当てたレイヤーは何も動かしません (ボーン名/パスを確認)。");
        }

        ImGui::TextColored(EditorTheme::Color(ThemeColor::Success), "✓ Include");
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "× Exclude");
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::TextMuted), "－ Inherit");
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "~ Mixed");
        ImGui::SameLine();
        ImGui::TextDisabled("| Weight: 0 red → 1 green | Shift+クリックで範囲選択");
        ImGui::BeginChild("##mask_hierarchy", { 0.0f, 300.0f }, true);
        for (int i = 0; i < static_cast<int>(maskSkeleton->nodes.size()); ++i)
            if (maskSkeleton->nodes[static_cast<size_t>(i)].parentIndex < 0) {
                drawNode(i, 0);
            }
        ImGui::EndChild();
    } else if (!s_mask.skeletonSourcePath.empty()) {
        ImGui::TextDisabled("スケルトンを読み込めませんでした。");
    } else {
        ImGui::TextDisabled("Skeleton Source に FBX を指定してください。");
    }

    ImGui::SeparatorText("Advanced Rules");
    int removeEntry = -1;
    if (ImGui::BeginTable("##mask_advanced_rules", 6,
                          ImGuiTableFlags_BordersInnerV |
                          ImGuiTableFlags_SizingStretchProp |
                          ImGuiTableFlags_NoSavedSettings |
                          ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY,
                          { 0.0f, ImGui::GetFrameHeightWithSpacing() * 9.0f },
                          std::max(ImGui::GetContentRegionAvail().x, 454.0f + ImGui::GetFontSize() * 12.0f))) {
        ImGui::TableSetupColumn("Bone", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Weight", ImGuiTableColumnFlags_WidthFixed, 104.0f);
        ImGui::TableSetupColumn("Depth", ImGuiTableColumnFlags_WidthFixed, 94.0f);
        ImGui::TableSetupColumn("Ramp", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("Children", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, 28.0f);
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(s_mask.entries.size()); ++i) {
            auto& entry = s_mask.entries[static_cast<size_t>(i)];
            ImGui::PushID(i);
            ImGui::TableNextRow();

            ImGui::TableNextColumn();
            char boneBuffer[256];
            std::snprintf(boneBuffer, sizeof(boneBuffer), "%s", entry.bonePath.c_str());
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::InputText("##bone", boneBuffer, sizeof(boneBuffer))) {
                entry.bonePath = boneBuffer;
                maskDirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("ボーン名 (\"Spine1\") またはパス (\"Hips/Spine/Spine1\")");
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderFloat("##w", &entry.weight, 0.0f, 1.0f, "w %.2f")) {
                maskDirty = true;
            }

            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragInt("##depth", &entry.blendDepth, 0.1f, 0, 8, "depth %d")) {
                maskDirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip(
                    "0 なら配下一律。1 以上でこのボーンから下へ段階的に weight を立ち上げ、\n"
                    "上半身/下半身の境界でポーズが折れるのを防ぎます。\n"
                    "ランプは「指定したボーン自身」から始まるため、depth を上げるほど\n"
                    "起点の骨は weight に届かなくなります (右の Ramp 列が実効値)。");
            }

            // ランプの実効値
            // RampedWeight = weight×(depth+1)/(blendDepth+1)。「Chest に weight 1.0 /
            // depth 2」は実効 0.33 になるが、この数字がどこにも出ていなかったため、
            // 編集した場所へそのまま出す。
            ImGui::TableNextColumn();
            {
                const std::vector<float> ramp =
                    maskaudit::BlendDepthRamp(entry.weight, entry.blendDepth);
                std::string rampText;
                for (std::size_t r = 0; r < ramp.size(); ++r) {
                    char value[16];
                    std::snprintf(value, sizeof(value), "%.2f", ramp[r]);
                    if (r > 0) {
                        rampText += " > ";
                    }
                    rampText += value;
                }
                const bool rootFallsShort =
                    !ramp.empty() && ramp.front() < entry.weight - 0.001f;
                ImGui::TextColored(rootFallsShort
                        ? EditorTheme::Color(ThemeColor::Warning)
                        : EditorTheme::Color(ThemeColor::TextMuted),
                    "%s", rampText.c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                    if (rootFallsShort) {
                        ImGui::SetTooltip(
                            "起点の %s は %.2f までしか効きません "
                            "(Base Layer が %.0f%% 残ります)。\n"
                            "weight どおりに効かせたいなら depth を 0 にしてください。",
                            entry.bonePath.empty() ? "(bone)" : entry.bonePath.c_str(),
                            ramp.front(), (1.0f - ramp.front()) * 100.0f);
                    } else {
                        ImGui::SetTooltip("起点から順に、この実効ウェイトで効きます。");
                    }
                }
            }

            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##children", &entry.includeChildren)) {
                maskDirty = true;
            }

            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) {
                removeEntry = i;
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeEntry >= 0) {
        s_mask.entries.erase(s_mask.entries.begin() + removeEntry);
        maskDirty = true;
    }
    if (ImGui::Button("Add Bone Entry")) {
        s_mask.entries.push_back(asset::AvatarMaskEntry{});
        maskDirty = true;
    }

    // スケルトンのボーンツリー (実効ウェイトのプレビュー)

    // 保存
    const ImGuiID maskActiveAfter = ImGui::GetActiveID();
    auto pushMaskCommand = [&](const asset::AvatarMaskAsset& before,
                               const asset::AvatarMaskAsset& after) {
        if (!ctx.undoStack || before == after) {
            return;
        }
        prepareMaskForSave();
        const asset::AvatarMaskAsset normalizedAfter = s_mask;
        if (before == normalizedAfter) {
            return;
        }

        EditorContext* context = &ctx;
        const std::string capturedPath = absPath;
        auto* liveMask = &maskDraft;
        std::string* livePath = &s_maskPath;
        auto* liveWriteTime = &s_maskWriteTime;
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
                util::FileSystem::GetFilename(capturedPath), "MASK", draft,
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
        ctx.undoStack->Push(std::make_unique<LambdaCommand>(
            "Edit Avatar Mask",
            [apply, normalizedAfter]() { apply(normalizedAfter); },
            [apply, before]() { apply(before); }));
    };

    if (!canRecordMaskUndo) {
        s_maskUndo.active = false;
        s_maskUndo.changed = false;
    } else {
        // アセットを切り替えたときに、前の .mask の操作と現在の操作を混ぜない。
        if (s_maskUndo.active && s_maskUndo.path != absPath) {
            s_maskUndo.active = false;
        }

        if (!s_maskUndo.active) {
            if (maskActiveAfter != 0 && maskActiveAfter != maskActiveBefore) {
                s_maskUndo.path = absPath;
                s_maskUndo.before = maskBeforeDraw;
                s_maskUndo.activeId = maskActiveAfter;
                s_maskUndo.active = true;
                s_maskUndo.changed = maskDirty;
            } else if (maskDirty) {
                // プリセット適用、ノードの一括変更、追加/削除などの即時操作。
                pushMaskCommand(maskBeforeDraw, s_mask);
            }
        } else if (maskActiveAfter == s_maskUndo.activeId) {
            s_maskUndo.changed |= maskDirty;
        } else {
            // 入力を離したフレームで、操作全体の before/after を 1 件に確定する。
            s_maskUndo.changed |= maskDirty;
            if (s_maskUndo.changed) {
                pushMaskCommand(s_maskUndo.before, s_mask);
            }
            s_maskUndo.active = false;
            s_maskUndo.changed = false;
            if (maskActiveAfter != 0) {
                s_maskUndo.path = absPath;
                s_maskUndo.before = s_mask;
                s_maskUndo.activeId = maskActiveAfter;
                s_maskUndo.active = true;
                s_maskUndo.changed = maskDirty;
            }
        }
    }

    ImGui::Spacing();
    const bool isMaskDirty = AssetDirtyRegistry::IsDirty(absPath) || maskDirty;
    if (maskDirty) {
        prepareMaskForSave();
        AssetDirtyRegistry::RegisterDraft(
            absPath, util::FileSystem::GetFilename(absPath), "MASK",
            maskDraft, [path = absPath, livePath = &s_maskPath,
             liveWriteTime = &s_maskWriteTime](const asset::AvatarMaskAsset& maskCopy) {
                const bool saved = asset::SaveAvatarMaskAsset(path, maskCopy);
                if (saved && *livePath == path) {
                    std::error_code error;
                    *liveWriteTime = std::filesystem::last_write_time(path, error);
                }
                return saved;
            });
    }
    if (ImGui::Button("Apply") ||
        (isMaskDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
        prepareMaskForSave();
        if (asset::SaveAvatarMaskAsset(absPath, s_mask)) {
            std::error_code error;
            s_maskWriteTime = std::filesystem::last_write_time(absPath, error);
            AssetDirtyRegistry::MarkClean(absPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert")) {
        s_mask = asset::AvatarMaskAsset{};
        (void)asset::LoadAvatarMaskAsset(absPath, s_mask);
        std::error_code error;
        s_maskWriteTime = std::filesystem::last_write_time(absPath, error);
        s_maskUndo.active = false;
        s_maskUndo.changed = false;
        AssetDirtyRegistry::MarkClean(absPath);
    }
    if (isMaskDirty) {
        ImGui::SameLine();
        ImGui::TextColored({ 1.0f, 0.8f, 0.2f, 1.0f }, "Modified");
    }

    // .mask 選択時は Inspector の最下部で、現在の編集状態をそのまま可視化する。
    // 別 Preview ウィンドウへ切り替えずに、木構造の変更結果とメッシュの色を同じ視線で
    // 確認できるようにする。保存前の s_mask を渡すため即時反映される。
    ImGui::SeparatorText("Animation Mask Preview");
    ImGui::TextDisabled("FBX mesh is colored by effective mask weight.");
    ImGui::TextColored(ImVec4(0.90f, 0.20f, 0.20f, 1.0f), "0.0 Excluded");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.90f, 0.85f, 0.20f, 1.0f), "0.5 Blended");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.20f, 0.90f, 0.35f, 1.0f), "1.0 Included");

    auto& s_animationMaskPreview = inspectorState.mask.preview;
    const float previewHeight =
        (std::max)(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing(), 180.0f);
    if (!s_animationMaskPreview.DrawPreview(ctx, absPath, s_mask, previewHeight)) {
        ImGui::TextDisabled("FBX と .mask を指定するとプレビューできます。");
    }
}

} // namespace fbzz::editor
