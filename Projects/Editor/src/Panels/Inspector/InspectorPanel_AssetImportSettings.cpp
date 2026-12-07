/// @file    InspectorPanel_AssetImportSettings.cpp
/// @brief   .meta サイドカー (インポート設定) 用 Inspector の描画。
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
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

void InspectorPanel::DrawImportSettingsAssetInspector(EditorContext& ctx, const std::string& absPath, AssetInspectorState& inspectorState)
{
    const std::string sourcePath = absPath.size() > 5 ? absPath.substr(0, absPath.size() - 5) : std::string{};
    if (asset::ClassifyAssetPath(sourcePath) == asset::AssetKind::Model) {
        ImGui::TextDisabled("Type: Model Import Settings");
        ImGui::Spacing();

        auto& modelDraft = inspectorState.model.draft;
        auto& modelDiscardEpoch = inspectorState.model.discardEpoch;
        auto& s_modelMetaPath = inspectorState.model.metaPath;
        auto& s_modelMetaWriteTime = inspectorState.model.metaWriteTime;
        auto& s_modelOptionsLoaded = inspectorState.model.optionsLoaded;
        std::error_code modelMetaTimeError;
        const auto currentModelMetaWriteTime =
            std::filesystem::last_write_time(absPath, modelMetaTimeError);
        const bool modelMetaExternallyUpdated =
            !modelMetaTimeError &&
            currentModelMetaWriteTime != s_modelMetaWriteTime &&
            !AssetDirtyRegistry::IsDirty(absPath);
        if (!modelDraft || s_modelMetaPath != absPath || modelMetaExternallyUpdated
            || modelDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
            s_modelMetaPath = absPath;
            modelDraft = AssetDirtyRegistry::FindDraft<FbxImportOptions>(absPath);
            s_modelOptionsLoaded = modelDraft != nullptr;
            if (!modelDraft) {
                modelDraft = std::make_shared<FbxImportOptions>();
                s_modelOptionsLoaded = FbxMetaSerializer::LoadOptions(sourcePath, *modelDraft);
            }
            s_modelMetaWriteTime = currentModelMetaWriteTime;
            modelDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
        }
        auto& s_modelOptions = *modelDraft;

        bool dirty = false;
        ImGui::SeparatorText("Source");
        ImGui::TextUnformatted(sourcePath.c_str());

        ImGui::SeparatorText("Model Import Settings");
        if (!s_modelOptionsLoaded) {
            ImGui::TextDisabled("No saved model settings; using defaults.");
        }
        static constexpr const char* kSourceDccNames[] = { "Auto Detect", "Maya / FBX SDK", "Blender" };
        int sourceDccIdx = static_cast<int>(s_modelOptions.sourceDcc);
        if (property::Combo("Source DCC", &sourceDccIdx, kSourceDccNames, 3)) {
            s_modelOptions.sourceDcc = static_cast<FbxSourceDcc>(sourceDccIdx);
            dirty = true;
        }

        ImGui::SetNextItemWidth(140.0f);
        dirty |= property::DragFloat("Unit Scale", &s_modelOptions.unitScaleMultiplier,
                                  0.01f, 0.001f, 100.0f, "%.3fx");
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("FBX の自動単位変換後に掛ける倍率。");
        }

        static constexpr const char* kUpAxisNames[] = { "Auto", "Y Up", "Z Up" };
        int upAxisIdx = static_cast<int>(s_modelOptions.upAxis);
        ImGui::SetNextItemWidth(140.0f);
        if (property::Combo("Source Up Axis", &upAxisIdx, kUpAxisNames, 3)) {
            s_modelOptions.upAxis = static_cast<FbxUpAxis>(upAxisIdx);
            dirty = true;
        }

        dirty |= property::Checkbox("Generate Normals", &s_modelOptions.generateNormals);
        dirty |= property::Checkbox("Generate Tangents", &s_modelOptions.generateTangents);

        dirty |= property::Checkbox("Auto-generate texture .meta", &s_modelOptions.generateTexDescriptors);

        static constexpr const char* kConventionNames[] = { "DirectX", "OpenGL" };
        int conventionIdx = static_cast<int>(s_modelOptions.normalMapConvention);
        if (property::Combo("Normal Map Convention", &conventionIdx, kConventionNames, 2)) {
            s_modelOptions.normalMapConvention = static_cast<NormalMapConvention>(conventionIdx);
            dirty = true;
        }

        static constexpr const char* kCompressionNames[] = {
            "Auto", "BC1", "BC3", "BC4", "BC5", "BC6H", "BC7", "None"
        };
        int compressionIdx = static_cast<int>(s_modelOptions.defaultCompression);
        if (property::Combo("Default Texture Compression", &compressionIdx, kCompressionNames, 8)) {
            s_modelOptions.defaultCompression = static_cast<asset::TextureCompression>(compressionIdx);
            dirty = true;
        }

        // Animation (Unity の Model Import Settings > Animation 相当)
        // .fbx.meta には既定から外れた設定しか書かないため、meta だけではクリップの
        // 全体像が出ない。原本を軽量スキャンして名前を並べ、meta の値を重ねて表示する。
        ImGui::SeparatorText("Animation");
        {
            // スキャン結果は FBX ごとにキャッシュする。毎フレーム開くと重い。
            auto& s_scannedFbxPath = inspectorState.model.scannedFbxPath;
            auto& s_scan = inspectorState.model.scan;
            if (s_scannedFbxPath != sourcePath) {
                s_scannedFbxPath = sourcePath;
                s_scan = FbxImportTool::Scan(sourcePath);
            }

            if (!s_scan.valid || s_scan.animNames.empty()) {
                ImGui::TextDisabled("No animation clips in this FBX.");
            } else {
                ImGui::TextDisabled(
                    "Loop Time bakes into the .anim on reimport.");
                if (ImGui::BeginTable("##ClipImportSettings", 5,
                                      ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
                    ImGui::TableSetupColumn("Clip", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("Start", ImGuiTableColumnFlags_WidthFixed, 64.0f);
                    ImGui::TableSetupColumn("End", ImGuiTableColumnFlags_WidthFixed, 64.0f);
                    ImGui::TableSetupColumn("Loop Time", ImGuiTableColumnFlags_WidthFixed, 80.0f);
                    ImGui::TableHeadersRow();

                    for (const std::string& clipName : s_scan.animNames) {
                        ImGui::PushID(clipName.c_str());
                        const auto findClip = [&]() {
                            return std::find_if(
                                s_modelOptions.clipSettings.begin(),
                                s_modelOptions.clipSettings.end(),
                                [&clipName](const AnimationClipImportSettings& settings) {
                                    return settings.name == clipName;
                                });
                        };
                        const auto currentIt = findClip();
                        AnimationClipImportSettings current = currentIt != s_modelOptions.clipSettings.end()
                            ? *currentIt : AnimationClipImportSettings{ .name = clipName };
                        const auto updateClip = [&](AnimationClipImportSettings next) {
                            const bool isDefault = !next.loop && next.startFrame == 0.0 &&
                                next.endFrame < 0.0 && next.outputName.empty();
                            auto it = findClip();
                            if (isDefault) {
                                if (it != s_modelOptions.clipSettings.end()) {
                                    s_modelOptions.clipSettings.erase(it);
                                }
                            } else if (it != s_modelOptions.clipSettings.end()) {
                                *it = std::move(next);
                            } else {
                                s_modelOptions.clipSettings.push_back(std::move(next));
                            }
                            dirty = true;
                        };
                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();
                        ImGui::TextUnformatted(clipName.c_str());

                        ImGui::TableNextColumn();
                        char outputNameBuffer[256] = {};
                        std::snprintf(outputNameBuffer, sizeof(outputNameBuffer), "%s",
                                      current.outputName.empty() ? clipName.c_str() : current.outputName.c_str());
                        if (ImGui::InputText("##name", outputNameBuffer, sizeof(outputNameBuffer))) {
                            current.outputName = std::string(outputNameBuffer) == clipName
                                ? std::string{} : std::string(outputNameBuffer);
                            updateClip(current);
                        }

                        ImGui::TableNextColumn();
                        float startFrame = static_cast<float>(current.startFrame);
                        if (ImGui::DragFloat("##start", &startFrame, 0.25f, 0.0f, 100000.0f, "%.1f")) {
                            current.startFrame = std::max(0.0f, startFrame);
                            updateClip(current);
                        }

                        ImGui::TableNextColumn();
                        float endFrame = static_cast<float>(current.endFrame);
                        if (ImGui::DragFloat("##end", &endFrame, 0.25f, -1.0f, 100000.0f, "%.1f")) {
                            current.endFrame = endFrame < 0.0f ? -1.0 : endFrame;
                            updateClip(current);
                        }

                        ImGui::TableNextColumn();
                        bool loop = current.loop;
                        if (ImGui::Checkbox("##loop", &loop)) {
                            current.loop = loop;
                            updateClip(current);
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }

            // Root Motion の抽出元を Inspector から直接指定する。自動判定だけでは
            // リグ固有の移動ノードを拾えないため、.anim 生成前の原本設定として .meta に保存する。
            ImGui::Spacing();
            char rootMotionBuffer[256] = {};
            std::snprintf(rootMotionBuffer, sizeof(rootMotionBuffer), "%s",
                          s_modelOptions.rootMotionNodeName.c_str());
            if (property::InputTextWithHint("Root Motion Node", "Auto Detect",
                                         rootMotionBuffer, sizeof(rootMotionBuffer))) {
                s_modelOptions.rootMotionNodeName = rootMotionBuffer;
                dirty = true;
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
                ImGui::SetTooltip("空欄は自動判定。指定したノードから Root Motion を抽出します。");
            }

            ImGui::SeparatorText("Sub Assets");
            ImGui::TextDisabled("空欄は全て選択。チェックを外すと選択対象を限定します。");
            auto drawSelectionList = [&dirty](const char* label,
                                               const std::vector<std::string>& allNames,
                                               std::vector<std::string>& selectedNames)
            {
                if (allNames.empty()) {
                    return;
                }
                ImGui::PushID(label);
                ImGui::TextDisabled("%s", label);
                ImGui::SameLine();
                if (ImGui::SmallButton("All")) {
                    // 空の配列はインポーター上で「全選択」を意味する。
                    selectedNames.clear();
                    dirty = true;
                }
                ImGui::BeginChild("##selection_list", { 0.0f, 120.0f }, true);
                for (const std::string& name : allNames) {
                    const bool allSelected = selectedNames.empty();
                    const bool selected = allSelected ||
                        std::find(selectedNames.begin(), selectedNames.end(), name)
                            != selectedNames.end();
                    bool checked = selected;
                    // FBX のメッシュ名は重複しうる ("Cube" が何個も並ぶ)。
                    ImGui::PushID(&name);
                    const bool toggled = ImGui::Checkbox(name.c_str(), &checked);
                    ImGui::PopID();
                    if (toggled) {
                        if (checked) {
                            if (!allSelected &&
                                std::find(selectedNames.begin(), selectedNames.end(), name)
                                    == selectedNames.end()) {
                                selectedNames.push_back(name);
                            }
                        } else {
                            if (allSelected) {
                                selectedNames = allNames;
                            }
                            selectedNames.erase(
                                std::remove(selectedNames.begin(), selectedNames.end(), name),
                                selectedNames.end());
                        }
                        dirty = true;
                    }
                }
                ImGui::EndChild();
                ImGui::PopID();
            };
            drawSelectionList("Meshes", s_scan.meshNames, s_modelOptions.selectedMeshNames);
            drawSelectionList("Animations", s_scan.animNames, s_modelOptions.selectedAnimNames);
        }

        if (dirty) {
            AssetDirtyRegistry::RegisterDraft(
                absPath,
                util::FileSystem::GetFilename(absPath),
                "MODEL META", modelDraft,
                [sourcePath](const FbxImportOptions& options) {
                    return FbxMetaSerializer::SaveOptions(sourcePath, options);
                });
        }

        const bool isModelMetaDirty = AssetDirtyRegistry::IsDirty(absPath) || dirty;
        if (ImGui::Button("Apply") ||
            (isModelMetaDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
            if (FbxMetaSerializer::SaveOptions(sourcePath, s_modelOptions)) {
                AssetDirtyRegistry::MarkClean(absPath);
                ctx.requests.Post(request::RefreshAssetBrowser{});
                s_modelOptionsLoaded = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Revert")) {
            s_modelOptions = {};
            s_modelOptionsLoaded = FbxMetaSerializer::LoadOptions(sourcePath, s_modelOptions);
            AssetDirtyRegistry::MarkClean(absPath);
        }
        ImGui::SameLine();
        if (ImGui::Button("Reimport...")) {
            ctx.requests.Post(request::OpenImportModal{ sourcePath });
        }

        if (isModelMetaDirty) {
            ImGui::SameLine();
            ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "Modified");
        }
        return;
    }
    // .tex descriptor
    ImGui::TextDisabled("Type: Texture Import Settings");
    ImGui::Spacing();

    // TexDescSerializer で読み込んで設定を表示・編集できるようにする
    auto& textureDraft = inspectorState.texture.draft;
    auto& textureDiscardEpoch = inspectorState.texture.discardEpoch;
    auto& s_texPath = inspectorState.texture.path;
    auto& s_texWriteTime = inspectorState.texture.writeTime;
    std::error_code texTimeError;
    const auto currentTexWriteTime = std::filesystem::last_write_time(absPath, texTimeError);
    const bool externallyUpdated = !texTimeError
        && currentTexWriteTime != s_texWriteTime
        && !AssetDirtyRegistry::IsDirty(absPath);
    // 「今フレームでディスクから読み直したか」。Sanitize はこのタイミングだけ走らせる
    // (毎フレーム正すと、値を触っている最中に書き戻してしまう)。
    bool texJustLoaded = false;
    if (!textureDraft || s_texPath != absPath || externallyUpdated
        || textureDiscardEpoch != AssetDirtyRegistry::DiscardEpoch()) {
        s_texPath = absPath;
        textureDraft = AssetDirtyRegistry::FindDraft<asset::TextureAsset>(absPath);
        if (!textureDraft) {
            textureDraft = std::make_shared<asset::TextureAsset>();
            asset::TexDescSerializer ser;
            if (!ser.Load(absPath, *textureDraft)) {
                textureDraft->settings = asset::DefaultSettingsForType(
                    asset::GuessTextureType(util::FileSystem::GetFilename(sourcePath)));
            }
            textureDraft->sourcePath = sourcePath;
            texJustLoaded = true;
        }
        s_texWriteTime = currentTexWriteTime;
        textureDiscardEpoch = AssetDirtyRegistry::DiscardEpoch();
    }
    auto& s_texAsset = *textureDraft;
    bool dirty = false;

    ImGui::SeparatorText("Source");
    ImGui::TextUnformatted(s_texAsset.sourcePath.c_str());

    ImGui::SeparatorText("Import Settings");
    auto& s = s_texAsset.settings;

    // 元画像の拡張子で分類し、この分類で意味を持つ項目だけを描く。全項目を無条件に
    // 並べると .hdr に sRGB/BC7 のような効きようがない設定が出る。表示の絞り込みと
    // 保存値の整合 (Sanitize) を同じ判定表から導く。
    const ImportCategory texCategory = CategoryForExtension(
        util::StringUtils::ToLower(util::FileSystem::GetExtension(sourcePath)));
    if (texJustLoaded) {
        SanitizeTextureSettings(texCategory, s);
    }
    const TextureFieldMask texMask = TextureFieldsFor(texCategory, s);

    ImGui::TextDisabled("Category: %s", ImportCategoryLabel(texCategory));

    // 画像選択から Sprite Editor までを 1 クリックにする (Unity の Sprite Editor 導線と同様)。
    // Texture Type の変更と .meta 作成を別々に要求せず、前処理を安全にまとめて行う。
    // Sprite として扱えない分類 (.hdr / .exr / .dds) では導線ごと出さない。押しても
    // Sanitize で Sprite 型が戻されるだけで、何も起きないボタンになるため。
    if (ctx.openSpriteEditor && IsTextureTypeAllowed(texCategory, asset::TextureType::Sprite)) {
        const bool hasPendingInspectorEdits = AssetDirtyRegistry::IsDirty(absPath);
        if (hasPendingInspectorEdits) {
            ImGui::BeginDisabled();
        }
        const char* spriteEditorLabel = s.type == asset::TextureType::Sprite
            ? "Open Sprite Editor"
            : "Convert to Sprite & Open";
        if (ImGui::Button(spriteEditorLabel)) {
            if (s.type != asset::TextureType::Sprite) {
                s = asset::DefaultSettingsForType(asset::TextureType::Sprite);
            }
            if (s.sprites.empty()) {
                asset::SpriteRect sprite;
                sprite.id = util::GenerateUUID();
                sprite.name = util::FileSystem::PathToUtf8(
                    util::FileSystem::PathFromUtf8(sourcePath).stem());
                s.sprites.push_back(std::move(sprite));
            }
            asset::TexDescSerializer serializer;
            if (serializer.Save(s_texAsset, absPath)) {
                AssetDirtyRegistry::MarkClean(absPath);
                ctx.requests.Post(request::RefreshAssetBrowser{});
                ctx.openSpriteEditor(absPath);
            }
        }
        if (hasPendingInspectorEdits) {
            ImGui::EndDisabled();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(hasPendingInspectorEdits
                ? "Apply or Revert the current Import Settings first"
                : "Create Sprite import settings and open Sprite Editor");
        }
        ImGui::Spacing();
    }

    if (DrawTextureTypeCombo("Type", texCategory, s.type)) {
        // デフォルトを再適用
        s = asset::DefaultSettingsForType(s.type);
        SanitizeTextureSettings(texCategory, s);
        dirty = true;
    }
    // sRGB はガンマ付きカラーにしか意味がない。法線・データマスク・HDR では出さない。
    if (texMask.srgb) {
        dirty |= property::Checkbox("sRGB", &s.srgb);
    }

    if (texMask.sprite) {
        ImGui::SeparatorText("Sprite");
        static constexpr const char* kSpriteModeNames[] = { "Single", "Multiple" };
        int spriteMode = static_cast<int>(s.spriteMode);
        if (property::Combo("Sprite Mode", &spriteMode, kSpriteModeNames, 2)) {
            s.spriteMode = static_cast<asset::SpriteMode>(spriteMode);
            dirty = true;
        }
        dirty |= ImGui::DragFloat(
            "Pixels Per Unit", &s.pixelsPerUnit, 1.0f, 0.001f, 10000.0f, "%.1f");

        const std::string imagePath =
            absPath.size() > 5 ? absPath.substr(0, absPath.size() - 5) : std::string{};
        const std::string baseName = util::FileSystem::PathToUtf8(
            util::FileSystem::PathFromUtf8(imagePath).stem());
        if (s.sprites.empty()) {
            asset::SpriteRect sprite;
            sprite.id = util::GenerateUUID();
            sprite.name = baseName.empty() ? "Sprite" : baseName;
            s.sprites.push_back(std::move(sprite));
            dirty = true;
        }
        if (s.spriteMode == asset::SpriteMode::Single && s.sprites.size() > 1) {
            s.sprites.resize(1);
            dirty = true;
        }

        if (s.spriteMode == asset::SpriteMode::Multiple) {
            auto& s_sliceColumns = inspectorState.texture.sliceColumns;
            auto& s_sliceRows = inspectorState.texture.sliceRows;
            ImGui::SeparatorText("Slice");
            ImGui::SetNextItemWidth(90.0f);
            property::InputInt("Columns", &s_sliceColumns);
            ImGui::SetNextItemWidth(90.0f);
            property::InputInt("Rows", &s_sliceRows);
            s_sliceColumns = std::clamp(s_sliceColumns, 1, 64);
            s_sliceRows = std::clamp(s_sliceRows, 1, 64);

            uint32_t textureWidth = 0;
            uint32_t textureHeight = 0;
            if (ctx.resources != nullptr) {
                const auto textureHandle = ctx.resources->Textures().Load(imagePath);
                if (const renderer::ITexture* texture = ctx.resources->Get(textureHandle)) {
                    textureWidth = texture->GetWidth();
                    textureHeight = texture->GetHeight();
                }
            }
            const bool canSlice = textureWidth > 0 && textureHeight > 0;
            if (!canSlice) {
                ImGui::BeginDisabled();
            }
            if (ImGui::Button("Slice Grid")) {
                const int sliceColumns = std::min(
                    s_sliceColumns, static_cast<int>(textureWidth));
                const int sliceRows = std::min(
                    s_sliceRows, static_cast<int>(textureHeight));
                s.sprites.clear();
                const uint32_t cellWidth =
                    textureWidth / static_cast<uint32_t>(sliceColumns);
                const uint32_t cellHeight =
                    textureHeight / static_cast<uint32_t>(sliceRows);
                for (int row = 0; row < sliceRows; ++row) {
                    for (int column = 0; column < sliceColumns; ++column) {
                        asset::SpriteRect sprite;
                        sprite.id = util::GenerateUUID();
                        sprite.name = baseName + "_" + std::to_string(
                            row * sliceColumns + column);
                        sprite.x = static_cast<uint32_t>(column) * cellWidth;
                        sprite.y = static_cast<uint32_t>(row) * cellHeight;
                        sprite.width = column == sliceColumns - 1
                            ? textureWidth - sprite.x : cellWidth;
                        sprite.height = row == sliceRows - 1
                            ? textureHeight - sprite.y : cellHeight;
                        s.sprites.push_back(std::move(sprite));
                    }
                }
                dirty = true;
            }
            if (!canSlice) {
                ImGui::EndDisabled();
            }
            if (!canSlice) {
                ImGui::SameLine();
                ImGui::TextDisabled("Texture preview must be loadable");
            }
            ImGui::SameLine();
            if (ImGui::Button("Add Sprite")) {
                asset::SpriteRect sprite;
                sprite.id = util::GenerateUUID();
                sprite.name = baseName + "_" + std::to_string(s.sprites.size());
                s.sprites.push_back(std::move(sprite));
                dirty = true;
            }
        }

        ImGui::SeparatorText("Sprite Rects");
        int removeIndex = -1;
        for (int i = 0; i < static_cast<int>(s.sprites.size()); ++i) {
            asset::SpriteRect& sprite = s.sprites[static_cast<size_t>(i)];
            ImGui::PushID(i);
            const std::string header = sprite.name.empty()
                ? "Sprite " + std::to_string(i) : sprite.name;
            if (ImGui::TreeNodeEx(header.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                char nameBuffer[256];
                std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", sprite.name.c_str());
                const std::string nameBeforeEdit = sprite.name;
                const bool spriteNameChanged =
                    property::InputText("Name", nameBuffer, sizeof(nameBuffer));
                if (spriteNameChanged) {
                    sprite.name = nameBuffer;
                    dirty = true;
                }
                if (s.spriteMode == asset::SpriteMode::Multiple) {
                    int rect[4] = {
                        static_cast<int>(sprite.x), static_cast<int>(sprite.y),
                        static_cast<int>(sprite.width), static_cast<int>(sprite.height)
                    };
                    if (ImGui::InputInt4("Rect (x,y,w,h)", rect)) {
                        sprite.x = static_cast<uint32_t>(std::max(0, rect[0]));
                        sprite.y = static_cast<uint32_t>(std::max(0, rect[1]));
                        sprite.width = static_cast<uint32_t>(std::max(0, rect[2]));
                        sprite.height = static_cast<uint32_t>(std::max(0, rect[3]));
                        dirty = true;
                    }
                } else {
                    ImGui::TextDisabled("Rect: Full Texture");
                }
                float pivot[2] = { sprite.pivotX, sprite.pivotY };
                if (widgets::DragAxes("Pivot", pivot, 2, 0.01f, 0.0f, 1.0f)) {
                    sprite.pivotX = std::clamp(pivot[0], 0.0f, 1.0f);
                    sprite.pivotY = std::clamp(pivot[1], 0.0f, 1.0f);
                    dirty = true;
                }
                float border[4] = {
                    sprite.borderLeft, sprite.borderTop,
                    sprite.borderRight, sprite.borderBottom
                };
                if (property::DragFloat4("Border (L,T,R,B)", border, 1.0f, 0.0f, 16384.0f)) {
                    sprite.borderLeft = std::max(0.0f, border[0]);
                    sprite.borderTop = std::max(0.0f, border[1]);
                    sprite.borderRight = std::max(0.0f, border[2]);
                    sprite.borderBottom = std::max(0.0f, border[3]);
                    dirty = true;
                }
                if (s.spriteMode == asset::SpriteMode::Multiple
                    && ImGui::Button("Remove")) {
                    removeIndex = i;
                }
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (removeIndex >= 0) {
            s.sprites.erase(s.sprites.begin() + removeIndex);
            dirty = true;
        }
    }

    // Compression
    // .dds は既にブロック圧縮済みで再エンコード経路を持たないため、セクションごと出さない。
    if (texMask.compression) {
        ImGui::SeparatorText("Compression");
        // 選択肢は型ごとに絞る (法線に BC1、HDR に BC7 等は破綻するため出さない)。
        if (DrawCompressionCombo("Format", texCategory, s.type, s.compression)) {
            dirty = true;
        }
        static constexpr const char* kQualNames[] = { "Fast", "Normal", "High" };
        int qualIdx = static_cast<int>(s.compressionQuality);
        if (property::Combo("Quality", &qualIdx, kQualNames, 3)) {
            s.compressionQuality = static_cast<asset::CompQuality>(qualIdx);
            dirty = true;
        }
    }

    // Mipmaps
    if (texMask.mipmaps) {
        ImGui::SeparatorText("Mipmaps");
        dirty |= property::Checkbox("Mipmaps", &s.mipmaps);
        if (texMask.mipDetail) {
            static constexpr const char* kMipFilterNames[] = { "Box", "Kaiser", "Lanczos" };
            int mipFIdx = static_cast<int>(s.mipFilter);
            if (property::Combo("Mip Filter", &mipFIdx, kMipFilterNames, 3)) {
                s.mipFilter = static_cast<asset::MipFilter>(mipFIdx);
                dirty = true;
            }
            dirty |= property::DragFloat("Mip Sharpen", &s.mipSharpen, 0.01f, 0.0f, 4.0f);
            dirty |= property::DragFloat("Mip Bias",    &s.mipBias,    0.01f, -4.0f, 4.0f);
        }
        // 縮小で崩れた法線の再正規化。法線マップ以外では効果がない。
        if (texMask.normalizeMips) {
            dirty |= property::Checkbox("Normalize Mipmaps", &s.normalizeMipmaps);
        }
    }

    // Normal Map
    if (texMask.flipGreen) {
        ImGui::SeparatorText("Normal Map");
        dirty |= property::Checkbox("Flip Green (OpenGL)", &s.flipGreen);
    }

    // Sampling
    // サンプラー状態は .dds でも実行時に効くので、圧縮を出さない分類でも表示する。
    if (texMask.sampling) {
        ImGui::SeparatorText("Sampling");
        static constexpr const char* kWrapNames[] = { "Repeat", "Clamp", "Mirror", "Border" };
        int wrapU = static_cast<int>(s.wrapU);
        int wrapV = static_cast<int>(s.wrapV);
        if (property::Combo("Wrap U", &wrapU, kWrapNames, 4)) {
            s.wrapU = static_cast<asset::TextureWrap>(wrapU);
            dirty = true;
        }
        if (property::Combo("Wrap V", &wrapV, kWrapNames, 4)) {
            s.wrapV = static_cast<asset::TextureWrap>(wrapV);
            dirty = true;
        }
        int anisoLv = static_cast<int>(s.anisoLevel);
        if (property::SliderInt("Aniso Level", &anisoLv, 1, 16)) {
            s.anisoLevel = static_cast<uint32_t>(anisoLv);
            dirty = true;
        }
    }

    // Resolution
    if (texMask.maxSize) {
        ImGui::SeparatorText("Resolution");
        int maxSize = static_cast<int>(s.maxSize);
        if (property::InputInt("Max Size", &maxSize)) {
            s.maxSize = static_cast<uint32_t>(std::max(1, maxSize));
            dirty = true;
        }
    }

    // Alpha
    // 法線・データマスクのアルファはチャンネルとして使うだけで、合成方式の概念がない。
    if (texMask.alpha) {
        ImGui::SeparatorText("Alpha");
        static constexpr const char* kAlphaNames[] = { "Straight", "Premultiplied", "None" };
        int alphaIdx = static_cast<int>(s.alphaMode);
        if (property::Combo("Alpha Mode", &alphaIdx, kAlphaNames, 3)) {
            s.alphaMode = static_cast<asset::AlphaMode>(alphaIdx);
            dirty = true;
        }
        dirty |= property::Checkbox("Alpha Dither", &s.alphaDither);
    }

    ImGui::Spacing();
    const bool isTxDirty = AssetDirtyRegistry::IsDirty(absPath) || dirty;
    if (dirty) {
        AssetDirtyRegistry::RegisterDraft(
            absPath,
            util::FileSystem::GetFilename(absPath),
            "TEX", textureDraft,
            [path = absPath](const asset::TextureAsset& textureAsset) {
                asset::TexDescSerializer ser;
                return ser.Save(textureAsset, path);
            });
    }

    if (ImGui::Button("Apply") || (isTxDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
        asset::TexDescSerializer ser;
        if (ser.Save(s_texAsset, absPath)) {
            AssetDirtyRegistry::MarkClean(absPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Revert")) {
        asset::TexDescSerializer ser;
        s_texAsset = {};
        if (!ser.Load(absPath, s_texAsset)) {
            s_texAsset.settings = asset::DefaultSettingsForType(
                asset::GuessTextureType(util::FileSystem::GetFilename(sourcePath)));
        }
        s_texAsset.sourcePath = sourcePath;
        AssetDirtyRegistry::MarkClean(absPath);
    }
    if (isTxDirty) {
        ImGui::SameLine();
        ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "Modified");
    }
    ImGui::SeparatorText("Preview");
    m_texturePreview.Draw(ctx, sourcePath, 240.0f);
}

} // namespace fbzz::editor
