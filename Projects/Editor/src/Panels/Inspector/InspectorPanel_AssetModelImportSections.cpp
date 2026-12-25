/// @file    InspectorPanel_AssetModelImportSections.cpp
/// @brief   モデル (.fbx.meta) の Import Settings を UI セクションごとの関数で描く。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorImportSettingsSections.hpp"
#include "InspectorCommon.hpp"
#include <Editor/EditorContext.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Core/Util/PathUtil.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <Editor/Import/Fbx/FbxMetaSerializer.hpp>
#include <Editor/UI/Localization.hpp>
#include <Engine/Asset/Texture/TextureAsset.hpp>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <system_error>

namespace fbzz::editor::inspector_import {

namespace {

/// @brief .meta の更新・破棄・対象変更に合わせて、編集中の draft を読み込み直す。
void SyncModelDraft(ModelImportInspectorState& state, const std::string& absPath, const std::string& sourcePath)
{
    auto& modelDraft = state.draft;
    auto& modelDiscardEpoch = state.discardEpoch;
    auto& s_modelMetaPath = state.metaPath;
    auto& s_modelMetaWriteTime = state.metaWriteTime;
    auto& s_modelOptionsLoaded = state.optionsLoaded;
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
}

/// @brief 単位・軸・法線・テクスチャ圧縮などの基本設定を描く。
/// @return 値が変わったら true。
bool DrawModelGeneralSettings(FbxImportOptions& options)
{
    bool dirty = false;
    static constexpr const char* kSourceDccNames[] = { "Auto Detect", "Maya / FBX SDK", "Blender" };
    int sourceDccIdx = static_cast<int>(options.sourceDcc);
    if (property::Combo("Source DCC", &sourceDccIdx, kSourceDccNames, 3)) {
        options.sourceDcc = static_cast<FbxSourceDcc>(sourceDccIdx);
        dirty = true;
    }

    ImGui::SetNextItemWidth(140.0f);
    dirty |= property::DragFloat("Unit Scale", &options.unitScaleMultiplier,
                              0.01f, 0.001f, 100.0f, "%.3fx");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(LOCT("Multiplier applied after the FBX automatic unit conversion."));
    }

    static constexpr const char* kUpAxisNames[] = { "Auto", "Y Up", "Z Up" };
    int upAxisIdx = static_cast<int>(options.upAxis);
    ImGui::SetNextItemWidth(140.0f);
    if (property::Combo("Source Up Axis", &upAxisIdx, kUpAxisNames, 3)) {
        options.upAxis = static_cast<FbxUpAxis>(upAxisIdx);
        dirty = true;
    }

    dirty |= property::Checkbox("Generate Normals", &options.generateNormals);
    dirty |= property::Checkbox("Generate Tangents", &options.generateTangents);

    dirty |= property::Checkbox("Auto-generate texture .meta", &options.generateTexDescriptors);

    static constexpr const char* kConventionNames[] = { "DirectX", "OpenGL" };
    int conventionIdx = static_cast<int>(options.normalMapConvention);
    if (property::Combo("Normal Map Convention", &conventionIdx, kConventionNames, 2)) {
        options.normalMapConvention = static_cast<NormalMapConvention>(conventionIdx);
        dirty = true;
    }

    static constexpr const char* kCompressionNames[] = {
        "Auto", "BC1", "BC3", "BC4", "BC5", "BC6H", "BC7", "None"
    };
    int compressionIdx = static_cast<int>(options.defaultCompression);
    if (property::Combo("Default Texture Compression", &compressionIdx, kCompressionNames, 8)) {
        options.defaultCompression = static_cast<asset::TextureCompression>(compressionIdx);
        dirty = true;
    }
    return dirty;
}

/// @brief アニメーションクリップごとの名前・範囲・Loop の表を描く。
/// @return 値が変わったら true。
bool DrawModelClipTable(FbxImportOptions& options, const FbxScanResult& scan)
{
    bool dirty = false;
    if (!scan.valid || scan.animNames.empty()) {
        widgets::NoteText(LOCT("No animation clips in this FBX."));
    } else {
        widgets::NoteText(LOCT("Loop Time bakes into the .anim on reimport."));
        if (ImGui::BeginTable("##ClipImportSettings", 5,
                              ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn(LOC("Clip"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(LOC("Name"), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(LOC("Start"), ImGuiTableColumnFlags_WidthFixed, 64.0f);
            ImGui::TableSetupColumn(LOC("End"), ImGuiTableColumnFlags_WidthFixed, 64.0f);
            ImGui::TableSetupColumn("Loop Time", ImGuiTableColumnFlags_WidthFixed, 80.0f);
            ImGui::TableHeadersRow();

            for (const std::string& clipName : scan.animNames) {
                ImGui::PushID(clipName.c_str());
                const auto findClip = [&]() {
                    return std::find_if(
                        options.clipSettings.begin(),
                        options.clipSettings.end(),
                        [&clipName](const AnimationClipImportSettings& settings) {
                            return settings.name == clipName;
                        });
                };
                const auto currentIt = findClip();
                AnimationClipImportSettings current = currentIt != options.clipSettings.end()
                    ? *currentIt : AnimationClipImportSettings{ .name = clipName };
                const auto updateClip = [&](AnimationClipImportSettings next) {
                    const bool isDefault = !next.loop && next.startFrame == 0.0 &&
                        next.endFrame < 0.0 && next.outputName.empty();
                    auto it = findClip();
                    if (isDefault) {
                        if (it != options.clipSettings.end()) {
                            options.clipSettings.erase(it);
                        }
                    } else if (it != options.clipSettings.end()) {
                        *it = std::move(next);
                    } else {
                        options.clipSettings.push_back(std::move(next));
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
    return dirty;
}

/// @brief Root Motion の抽出元ノード名の入力欄を描く。
/// @return 値が変わったら true。
bool DrawModelRootMotionField(FbxImportOptions& options)
{
    bool dirty = false;
    // Root Motion の抽出元を Inspector から直接指定する。自動判定だけでは
    // リグ固有の移動ノードを拾えないため、.anim 生成前の原本設定として .meta に保存する。
    ImGui::Spacing();
    char rootMotionBuffer[256] = {};
    std::snprintf(rootMotionBuffer, sizeof(rootMotionBuffer), "%s",
                  options.rootMotionNodeName.c_str());
    if (property::InputTextWithHint("Root Motion Node", "Auto Detect",
                                 rootMotionBuffer, sizeof(rootMotionBuffer))) {
        options.rootMotionNodeName = rootMotionBuffer;
        dirty = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(LOCT("Empty means auto-detect. Extracts Root Motion from the specified node."));
    }
    return dirty;
}

/// @brief 取り込むメッシュとアニメーションを絞り込むチェックリストを描く。
/// @return 値が変わったら true。
bool DrawModelSubAssetSelection(FbxImportOptions& options, const FbxScanResult& scan)
{
    bool dirty = false;
    ImGui::SeparatorText(LOC("Sub Assets"));
    widgets::NoteText(LOCT("Empty selects all. Unchecking limits the selection targets."));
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
        if (ImGui::SmallButton(LOC("All"))) {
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
    drawSelectionList("Meshes", scan.meshNames, options.selectedMeshNames);
    drawSelectionList("Animations", scan.animNames, options.selectedAnimNames);
    return dirty;
}

/// @brief 変更を Dirty 登録し、Apply / Revert / Reimport ボタンと Modified 表示を描く。
void DrawModelApplyBar(EditorContext& ctx, ModelImportInspectorState& state, const std::string& absPath,
                       const std::string& sourcePath, bool dirty)
{
    auto& modelDraft = state.draft;
    auto& s_modelOptions = *state.draft;
    auto& s_modelOptionsLoaded = state.optionsLoaded;
    if (dirty) {
        AssetDirtyRegistry::RegisterDraft(
            absPath,
            util::path_util::GetFilename(absPath),
            "MODEL META", modelDraft,
            [sourcePath](const FbxImportOptions& options) {
                return FbxMetaSerializer::SaveOptions(sourcePath, options);
            });
    }

    const bool isModelMetaDirty = AssetDirtyRegistry::IsDirty(absPath) || dirty;
    if (ImGui::Button(LOC("Apply")) ||
        (isModelMetaDirty && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S))) {
        if (FbxMetaSerializer::SaveOptions(sourcePath, s_modelOptions)) {
            AssetDirtyRegistry::MarkClean(absPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
            s_modelOptionsLoaded = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Revert"))) {
        s_modelOptions = {};
        s_modelOptionsLoaded = FbxMetaSerializer::LoadOptions(sourcePath, s_modelOptions);
        AssetDirtyRegistry::MarkClean(absPath);
    }
    ImGui::SameLine();
    if (ImGui::Button(LOC("Reimport..."))) {
        ctx.requests.Post(request::OpenImportModal{ sourcePath });
    }

    if (isModelMetaDirty) {
        ImGui::SameLine();
        ImGui::TextColored({1.0f, 0.8f, 0.2f, 1.0f}, "%s", LOCT("Modified"));
    }
}

} // namespace

void DrawModelImportSettings(EditorContext& ctx, const std::string& absPath, const std::string& sourcePath,
                             ModelImportInspectorState& state)
{
    widgets::NoteText(LOCT("Type: Model Import Settings"));
    ImGui::Spacing();

    SyncModelDraft(state, absPath, sourcePath);
    FbxImportOptions& options = *state.draft;

    bool dirty = false;
    ImGui::SeparatorText(LOC("Source"));
    ImGui::TextUnformatted(sourcePath.c_str());

    ImGui::SeparatorText(LOC("Model Import Settings"));
    if (!state.optionsLoaded) {
        widgets::NoteText(LOCT("No saved model settings; using defaults."));
    }
    dirty |= DrawModelGeneralSettings(options);

    // Animation
    // .fbx.meta には既定から外れた設定しか書かないため、meta だけではクリップの
    // 全体像が出ない。原本を軽量スキャンして名前を並べ、meta の値を重ねて表示する。
    ImGui::SeparatorText(LOC("Animation"));
    // スキャン結果は FBX ごとにキャッシュする。毎フレーム開くと重い。
    if (state.scannedFbxPath != sourcePath) {
        state.scannedFbxPath = sourcePath;
        state.scan = FbxImportTool::Scan(sourcePath);
    }
    dirty |= DrawModelClipTable(options, state.scan);
    dirty |= DrawModelRootMotionField(options);
    dirty |= DrawModelSubAssetSelection(options, state.scan);

    DrawModelApplyBar(ctx, state, absPath, sourcePath, dirty);
}

} // namespace fbzz::editor::inspector_import
