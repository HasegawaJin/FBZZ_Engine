/// @file    AnimationGraphPanel_BlendTree.cpp
/// @brief   Blend Tree のキャンバス・警告・エディターと、クリップ / パラメーター選択の共有部品。
/// @author  Hasegawa Jin
/// @date    2026-12-08

#include "AnimationGraphPanelInternal.hpp"

#include <Engine/Asset/Model/Import/ModelSource.hpp>
#include <Editor/Panels/Animation/AnimationGraphPanel.hpp>
#include <Editor/Panels/Animation/AnimationGraphInspector.hpp>
#include <Editor/Panels/Animation/AnimationPreview.hpp>
#include <Editor/Play/PlayModeController.hpp>
#include <Editor/Scene/Editing/Selection.hpp>
#include <Engine/Asset/AssetManager.hpp>
#include <Engine/Asset/Animation/Clips/AnimationClip.hpp>
#include <Engine/Asset/Animation/Controllers/AnimatorControllerAsset.hpp>
#include <Engine/Scene/Components/Animation/AnimatorControllerBinding.hpp>
#include <Engine/Asset/Animation/Rig/AvatarMaskAsset.hpp>
#include <Engine/Asset/Model/Model.hpp>
#include <Engine/Asset/Animation/Rig/Skeleton.hpp>
#include <Core/Profiler/ProfileScope.hpp>
#include <Editor/EditorContext.hpp>
#include <Editor/GraphEditor/AnimatorGraphOps.hpp>
#include <Editor/GraphEditor/GraphLayoutAlgo.hpp>
#include <Editor/GraphEditor/GraphLayout.hpp>
#include <Editor/Animation/AnimatorMaskAudit.hpp>
#include <Editor/Asset/Storage/AssetDirtyRegistry.hpp>
#include <Editor/Asset/Storage/AssetPath.hpp>
#include <Editor/UI/Appearance/EditorTheme.hpp>
#include <Editor/UI/Appearance/EditorIcons.hpp>
#include <Editor/UI/Widgets/ImGuiWidgets.hpp>
#include <Editor/UI/Widgets/Toast.hpp>
#include <Editor/Scene/Editing/UndoStack.hpp>
#include <Editor/UI/Localization.hpp>
#include <Core/Logger/Logger.hpp>
#include <Engine/Scene/Components/Animation/AnimatorComponent.hpp>
#include <Engine/Scene/Components/Geometry/SkinnedMeshRenderer.hpp>
#include <Engine/Scene/GameObject.hpp>
#include <Engine/Asset/References/AssetSidecarPath.hpp>
#include <Core/Util/PathUtil.hpp>
#include <Core/Util/StringUtils.hpp>
#include <imgui_internal.h>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <Engine/Asset/Registry/AssetKind.hpp>

namespace fbzz::editor {

using namespace animgraph;

namespace {

bool DrawFloatParameterCombo(EditorContext& ctx,
                             const char* label,
                             const scene::AnimatorComponent& animator,
                             std::string& parameterName)
{
    const char* preview = parameterName.empty() ? LOCT("<Select Float Parameter>") : parameterName.c_str();
    bool changed = false;
    if (ImGui::BeginCombo(LOC(label), preview)) {
        for (const auto& parameter : animator.parameters) {
            if (parameter.type != scene::ParamType::Float) {
                continue;
            }
            const bool selected = parameter.name == parameterName;
            if (ImGui::Selectable(parameter.name.c_str(), selected)) {
                parameterName = parameter.name;
                changed = true;
            }
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (changed) {
        MarkDirty(ctx);
    }
    return changed;
}

void DrawBlendTreeWarnings(const scene::AnimatorComponent& animator,
                           const scene::AnimationState& state)
{
    const auto warning = [](const char* text) {
        ImGui::TextColored(ImVec4(1.0f, 0.68f, 0.25f, 1.0f), LOCT("Warning: %s"), text);
    };

    if (state.mode == scene::AnimationStateMode::BlendTree1D) {
        if (!HasFloatParameter(animator, state.blendTree1D.paramName)) {
            warning(LOCT("Select an existing Float parameter."));
        }
        if (state.blendTree1D.motions.empty()) {
            warning(LOCT("Add at least one motion."));
        }
        for (size_t i = 0; i < state.blendTree1D.motions.size(); ++i) {
            const auto& motion = state.blendTree1D.motions[i];
            if (motion.sourcePath.empty()) {
                warning(LOCT("A motion has no source."));
            }
            for (size_t j = i + 1; j < state.blendTree1D.motions.size(); ++j) {
                if (std::abs(
                        motion.threshold -
                        state.blendTree1D.motions[j].threshold) <= 0.0001f) {
                    warning(LOCT("Duplicate thresholds produce an abrupt selection."));
                    return;
                }
            }
        }
        return;
    }

    if (!HasFloatParameter(animator, state.blendTree2D.paramX) ||
        !HasFloatParameter(animator, state.blendTree2D.paramY)) {
        warning(LOCT("Select existing Float parameters for both axes."));
    }
    if (state.blendTree2D.paramX == state.blendTree2D.paramY &&
        !state.blendTree2D.paramX.empty()) {
        warning(LOCT("X and Y use the same parameter."));
    }
    if (state.blendTree2D.motions.empty()) {
        warning(LOCT("Add at least one motion."));
    }
    for (size_t i = 0; i < state.blendTree2D.motions.size(); ++i) {
        const auto& motion = state.blendTree2D.motions[i];
        if (motion.sourcePath.empty()) {
            warning(LOCT("A motion has no source."));
        }
        for (size_t j = i + 1; j < state.blendTree2D.motions.size(); ++j) {
            const auto& other = state.blendTree2D.motions[j];
            if (std::abs(motion.posX - other.posX) <= 0.0001f &&
                std::abs(motion.posY - other.posY) <= 0.0001f) {
                warning(LOCT("Duplicate 2D positions cannot be blended reliably."));
                return;
            }
        }
    }
}

} // namespace

namespace animgraph {

/// @note State / Motion の Source として受け付けられるアセットか。
/// @note .anim = クリップ単体、.fbx / .fzasset / .asset = クリップを内包するモデルコンテナ。
/// @note AnimatorSystem::LoadClips が実際に読める形だけを許可し、UI 側で無効な参照を作らせない。
bool IsAnimationSourceAsset(const std::string& path)
{
    const std::string lower = util::StringUtils::ToLower(path);
    return asset::ClassifyAssetPath(lower) == asset::AssetKind::Animation
        || asset::IsModelSourcePath(lower)
        || util::StringUtils::EndsWith(lower, asset::FZASSET_EXTENSION)
        || asset::ClassifyAssetPath(lower) == asset::AssetKind::GenericAsset;
}

/// @note ドロップされたアセットパスから State の初期名を作る。
/// @note "@" 以降を採る: FBX から焼かれたクリップは `<Model>@<Clip>.anim` 命名なので、
/// @note       ファイル名そのままだとどの State も "Player@..." で始まり、グラフ上で見分けられない。
std::string StateNameFromAssetPath(const std::string& path)
{
    std::string stem = util::path_util::ToUtf8(
        util::path_util::FromUtf8(path).stem());
    if (const auto at = stem.find_last_of('@'); at != std::string::npos && at + 1 < stem.size()) {
        stem = stem.substr(at + 1);
    }
    return stem.empty() ? std::string("NewState") : stem;
}

/// @note クリップの取得元アセットを選ぶ欄。
/// @note 手書きの InputText + AcceptDragDropPayload だと検索ピッカーが無く、拡張子も検証しない。
/// @note widgets::AssetPathField が検索・型フィルター・Ping・D&D を 1 箇所で持っている。
bool DrawAnimationSource(EditorContext& ctx,
                         const char* label,
                         scene::AnimatorComponent& animator,
                         std::string& sourcePath)
{
    // .anim = クリップ単体、.fbx = インポート元、.asset/.fzasset = インポート済みモデル。
    // ランタイム (AnimatorSystem::LoadClips) は .anim を直接ロードする経路を持ち、
    // 「1 クリップ = 1 .anim」が標準の指定方法なので、フィルターから外さないこと。
    const bool changed = widgets::AssetPathField(
        label, sourcePath, ".anim,.asset,.fzasset,.fbx,.obj,.gltf,.glb", ctx.projectRoot);
    if (changed) {
        animator.clips.clear();
        animator.sharedClips.clear();
        animator.rootMotionSamples.clear();
        animator.clipSourcePaths.clear();
        animator.clipsLoaded = false;
        MarkDirty(ctx);
    }
    return changed;
}

/// @note 指定された Source / Clip の実再生秒数を返し、Graph UI の Length 表示に使用する。
/// @note Source / Clip 名 / index から実体のクリップを引く。Length 表示と Loop Time の引き継ぎが
/// @note 同じ探索を要るので、片方だけ規則を変えると表示と参照が別のクリップになる。
const asset::AnimationClip* FindClip(const scene::AnimatorComponent& animator,
                                     const std::string& sourcePath,
                                     const std::string& clipName,
                                     int clipIndex)
{
    const asset::AnimationClip* found = nullptr;
    for (size_t i = 0; i < animator.ClipCount(); ++i) {
        if (!sourcePath.empty() &&
            (i >= animator.clipSourcePaths.size() ||
             animator.clipSourcePaths[i] != sourcePath)) {
            continue;
        }
        if (!found) {
            found = &animator.ClipAt(i);
        }
        if (!clipName.empty() && animator.ClipAt(i).name == clipName) {
            found = &animator.ClipAt(i);
            break;
        }
    }
    if (!found && clipIndex >= 0 &&
        clipIndex < static_cast<int>(animator.ClipCount())) {
        found = &animator.ClipAt(static_cast<size_t>(clipIndex));
    }
    return found;
}

float GetClipLength(const scene::AnimatorComponent& animator,
                    const std::string& sourcePath,
                    const std::string& clipName,
                    int clipIndex)
{
    const asset::AnimationClip* clip = FindClip(animator, sourcePath, clipName, clipIndex);
    return clip ? static_cast<float>(clip->GetDurationSeconds()) : 0.0f;
}

/// @note sourcePath が指す共有クリップを読み込む (未読込のときだけ)。
/// @note Clip コンボとキャンバスへのアセットドロップが同じ読み込みを要るので切り出す。
/// @note `.anim` は「1 ファイル = 1 クリップ」でモデルコンテナではないため、`Load<Model>` に渡すと
/// @note 必ず失敗する。AnimatorSystem::LoadClips と同じ分岐をここにも置く。
void EnsureSourceClipsLoaded(scene::AnimatorComponent& animator, const std::string& sourcePath)
{
    if (sourcePath.empty()) {
        return;
    }
    const bool alreadyLoaded = std::any_of(
        animator.clipSourcePaths.begin(),
        animator.clipSourcePaths.end(),
        [&sourcePath](const std::string& loadedSource) {
            return loadedSource == sourcePath;
        });
    if (alreadyLoaded) {
        return;
    }

    if (asset::ClassifyAssetPath(sourcePath) == asset::AssetKind::Animation) {
        const auto handle = asset::AssetManager::Load<asset::AnimationClip>(sourcePath);
        if (const asset::AnimationClip* clip = asset::AssetManager::Get(handle)) {
            animator.sharedClips.push_back({handle, {}, 0});
            animator.clipSourcePaths.push_back(sourcePath);
        }
        return;
    }

    const auto modelHandle = asset::AssetManager::Load<asset::Model>(sourcePath);
    if (const auto* model = asset::AssetManager::Get(modelHandle)) {
        for (uint32_t index = 0; index < model->clips.size(); ++index) {
            animator.sharedClips.push_back({{}, modelHandle, index});
            animator.clipSourcePaths.push_back(sourcePath);
        }
    }
}

bool DrawClipCombo(EditorContext& ctx,
                   const char* label,
                   scene::AnimatorComponent& animator,
                   const std::string& sourcePath,
                   std::string& clipName,
                   int& clipIndex)
{
    EnsureSourceClipsLoaded(animator, sourcePath);

    const char* preview = clipName.empty() ? "<Auto / First Clip>" : clipName.c_str();
    bool changed = false;
    if (ImGui::BeginCombo(label, preview)) {
        if (ImGui::Selectable(LOC("<Auto / First Clip>"), clipName.empty())) {
            clipName.clear();
            clipIndex = -1;
            changed = true;
        }
        for (int i = 0; i < static_cast<int>(animator.ClipCount()); ++i) {
            if (!sourcePath.empty() &&
                (i >= static_cast<int>(animator.clipSourcePaths.size()) ||
                 animator.clipSourcePaths[static_cast<size_t>(i)] != sourcePath)) {
                continue;
            }
            const auto& clip = animator.ClipAt(static_cast<size_t>(i));
            const bool selected = clipName == clip.name;
            // 別の FBX から来たクリップは同名 ("mixamo.com" など) になりうる。
            ImGui::PushID(i);
            if (ImGui::Selectable(clip.name.c_str(), selected)) {
                clipName = clip.name;
                clipIndex = i;
                changed = true;
            }
            ImGui::PopID();
            if (selected) {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }
    if (changed) {
        MarkDirty(ctx);
    }
    const float clipLength =
        GetClipLength(animator, sourcePath, clipName, clipIndex);
    if (clipLength > 0.0f) {
        ImGui::TextDisabled(LOCT("Clip Length: %.3f s"), clipLength);
    } else {
        widgets::NoteText(LOCT("Clip Length: unavailable"));
    }
    return changed;
}

void DrawBlendTreeEditor(EditorContext& ctx,
                         scene::AnimatorComponent& animator,
                         scene::AnimationState& state)
{
    static constexpr const char* MODE_NAMES[] = { "Clip", "Blend Tree 1D", "Blend Tree 2D" };
    int mode = static_cast<int>(state.mode);
    if (widgets::ItemCombo(LOC("Mode"), &mode, MODE_NAMES, 3)) {
        state.mode = static_cast<scene::AnimationStateMode>(mode);
        MarkDirty(ctx);
    }

    if (state.mode == scene::AnimationStateMode::Clip) {
        DrawAnimationSource(ctx, "Animation (.anim)##state_source", animator, state.sourcePath);
        if (DrawClipCombo(
                ctx,
                "Clip",
                animator,
                state.sourcePath,
                state.clipName,
                state.clipIndex)) {
            // クリップを選び直したら、そのクリップの Loop Time を State の既定値にする。
            // 実行時の権威は state.loop のまま (設計判断 A)。クリップ側を権威にすると、
            // 今動いているコントローラーの再生が黙って変わる。
            if (const asset::AnimationClip* clip =
                    FindClip(animator, state.sourcePath, state.clipName, state.clipIndex)) {
                state.loop = clip->loop;
            }
        }
        return;
    }

    DrawBlendTreeWarnings(animator, state);

    auto drawMotion = [&](scene::BlendTreeMotion& motion, bool is2D) {
        DrawAnimationSource(ctx, "Source", animator, motion.sourcePath);
        DrawClipCombo(
            ctx,
            "Clip",
            animator,
            motion.sourcePath,
            motion.clipName,
            motion.clipIndex);
        if (is2D) {
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::DragFloat("X", &motion.posX, 0.01f)) {
                MarkDirty(ctx);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(110.0f);
            if (ImGui::DragFloat("Y", &motion.posY, 0.01f)) {
                MarkDirty(ctx);
            }
        } else if (ImGui::DragFloat(LOC("Threshold"), &motion.threshold, 0.01f)) {
            MarkDirty(ctx);
        }
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::DragFloat(LOC("Motion Speed"), &motion.speed, 0.01f, -10.0f, 10.0f)) {
            MarkDirty(ctx);
        }
        if (ImGui::DragFloat(LOC("Motion IK"), &motion.ikWeight, 0.01f, 0.0f, 1.0f)) {
            MarkDirty(ctx);
        }
    };

    if (state.mode == scene::AnimationStateMode::BlendTree1D) {
        DrawFloatParameterCombo(ctx, "Parameter", animator, state.blendTree1D.paramName);
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::DragFloat(
                LOC("Damp Time"), &state.blendTree1D.dampTime,
                0.01f, 0.0f, 2.0f, "%.2f s")) {
            MarkDirty(ctx);
        }
        if (ImGui::Checkbox(LOC("Sync Normalized Time"), &state.blendTree1D.syncNormalizedTime)) {
            MarkDirty(ctx);
        }
        ImGui::TextDisabled(
            LOCT("Runtime: Raw %.3f  |  Blended %.3f"),
            animator.GetFloat(state.blendTree1D.paramName),
            state.blendTree1D.dampedValueInitialized
                ? state.blendTree1D.dampedValue
                : animator.GetFloat(state.blendTree1D.paramName));
        int removeIndex = -1;
        int duplicateIndex = -1;
        for (int i = 0; i < static_cast<int>(state.blendTree1D.motions.size()); ++i) {
            ImGui::PushID(i);
            auto& motion = state.blendTree1D.motions[static_cast<size_t>(i)];
            char header[160]{};
            std::snprintf(
                header, sizeof(header), LOCT("Motion %d  |  %.3f  |  %s"),
                i + 1, motion.threshold,
                motion.clipName.empty() ? "<No Clip>" : motion.clipName.c_str());
            const bool open = ImGui::CollapsingHeader(
                header, ImGuiTreeNodeFlags_DefaultOpen);
            if (open) {
                drawMotion(motion, false);
            }
            if (open && ImGui::SmallButton(LOC("Duplicate"))) {
                duplicateIndex = i;
            }
            if (open) {
                ImGui::SameLine();
            }
            if (ImGui::SmallButton(LOC("Remove"))) {
                removeIndex = i;
            }
            ImGui::PopID();
        }
        if (duplicateIndex >= 0) {
            auto copy = state.blendTree1D.motions[static_cast<size_t>(duplicateIndex)];
            copy.threshold += 0.1f;
            state.blendTree1D.motions.insert(
                state.blendTree1D.motions.begin() + duplicateIndex + 1, copy);
            MarkDirty(ctx);
        }
        if (removeIndex >= 0) {
            state.blendTree1D.motions.erase(
                state.blendTree1D.motions.begin() + removeIndex);
            MarkDirty(ctx);
        }
        if (ImGui::Button(LOC("+ Motion"))) {
            scene::BlendTreeMotion motion;
            if (animator.ClipCount() != 0) {
                motion.clipName = animator.ClipAt(0).name;
                motion.clipIndex = 0;
            }
            if (!state.blendTree1D.motions.empty()) {
                motion.threshold = state.blendTree1D.motions.back().threshold + 1.0f;
            }
            state.blendTree1D.motions.push_back(std::move(motion));
            MarkDirty(ctx);
        }
        ImGui::SameLine();
        if (ImGui::Button(LOC("Sort Thresholds"))) {
            std::sort(state.blendTree1D.motions.begin(), state.blendTree1D.motions.end(),
                [](const auto& a, const auto& b) { return a.threshold < b.threshold; });
            MarkDirty(ctx);
        }
    } else {
        DrawFloatParameterCombo(ctx, "Parameter X", animator, state.blendTree2D.paramX);
        DrawFloatParameterCombo(ctx, "Parameter Y", animator, state.blendTree2D.paramY);
        static constexpr const char* TYPE_NAMES[] = {
            "Simple Directional", "Freeform Cartesian"
        };
        int type = static_cast<int>(state.blendTree2D.type);
        if (widgets::ItemCombo(LOC("2D Type"), &type, TYPE_NAMES, 2)) {
            state.blendTree2D.type = static_cast<scene::BlendTree2DType>(type);
            MarkDirty(ctx);
        }
        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::DragFloat(
                LOC("Damp Time##2D"), &state.blendTree2D.dampTime,
                0.01f, 0.0f, 2.0f, "%.2f s")) {
            MarkDirty(ctx);
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", LOCT("Smooths both axes. 0 makes direction changes snap."));
        }
        if (ImGui::Checkbox(
                LOC("Sync Normalized Time##2D"), &state.blendTree2D.syncNormalizedTime)) {
            MarkDirty(ctx);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(
                "%s", LOCT("Share one 0..1 phase across motions.\n"
                "Needed when rings of different clip lengths overlap (walk vs run)."));

        const ImVec2 previewSize(
            std::clamp(ImGui::GetContentRegionAvail().x, 220.0f, 420.0f),
            220.0f);
        const ImVec2 previewMin = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##BlendTree2DPreview", previewSize);
        const ImVec2 previewEnd = ImGui::GetCursorScreenPos();
        const ImVec2 previewMax(
            previewMin.x + previewSize.x, previewMin.y + previewSize.y);
        ImDrawList* drawList = ImGui::GetWindowDrawList();
        drawList->AddRectFilled(previewMin, previewMax, IM_COL32(24, 27, 31, 255));
        drawList->AddRect(previewMin, previewMax, IM_COL32(95, 105, 118, 255));
        const ImVec2 center(
            (previewMin.x + previewMax.x) * 0.5f,
            (previewMin.y + previewMax.y) * 0.5f);
        drawList->AddLine(
            ImVec2(previewMin.x, center.y), ImVec2(previewMax.x, center.y),
            IM_COL32(65, 72, 82, 255));
        drawList->AddLine(
            ImVec2(center.x, previewMin.y), ImVec2(center.x, previewMax.y),
            IM_COL32(65, 72, 82, 255));

        float range = 1.0f;
        for (const auto& motion : state.blendTree2D.motions)
            range = (std::max)(
                range, (std::max)(std::abs(motion.posX), std::abs(motion.posY)));
        const float scale = ((std::min)(previewSize.x, previewSize.y) * 0.42f) / range;
        for (int i = 0; i < static_cast<int>(state.blendTree2D.motions.size()); ++i) {
            auto& motion = state.blendTree2D.motions[static_cast<size_t>(i)];
            const ImVec2 point(
                center.x + motion.posX * scale,
                center.y - motion.posY * scale);
            ImGui::PushID(i);
            ImGui::SetCursorScreenPos(ImVec2(point.x - 8.0f, point.y - 8.0f));
            ImGui::InvisibleButton("##MotionPoint", ImVec2(16.0f, 16.0f));
            const bool hovered = ImGui::IsItemHovered();
            const bool active = ImGui::IsItemActive();
            if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                motion.posX = (mouse.x - center.x) / scale;
                motion.posY = (center.y - mouse.y) / scale;
                MarkDirty(ctx);
            }
            drawList->AddCircleFilled(
                point, active ? 7.0f : 5.0f,
                hovered ? IM_COL32(255, 218, 132, 255)
                        : IM_COL32(255, 174, 72, 255));
            if (hovered)
                ImGui::SetTooltip(
                    LOCT("%s\nX %.3f  Y %.3f\nDrag to move"),
                    motion.clipName.empty() ? LOCT("<No Clip>") : motion.clipName.c_str(),
                    motion.posX, motion.posY);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(previewEnd);
        const ImVec2 runtimePoint(
            center.x + animator.GetFloat(state.blendTree2D.paramX) * scale,
            center.y - animator.GetFloat(state.blendTree2D.paramY) * scale);
        drawList->AddCircle(
            runtimePoint, 7.0f, IM_COL32(78, 208, 255, 255), 0, 2.0f);
        ImGui::TextDisabled(
            LOCT("Runtime: X %.3f  Y %.3f | Drag orange points to edit"),
            animator.GetFloat(state.blendTree2D.paramX),
            animator.GetFloat(state.blendTree2D.paramY));

        int removeIndex = -1;
        int duplicateIndex = -1;
        for (int i = 0; i < static_cast<int>(state.blendTree2D.motions.size()); ++i) {
            ImGui::PushID(i);
            auto& motion = state.blendTree2D.motions[static_cast<size_t>(i)];
            char header[192]{};
            std::snprintf(
                header, sizeof(header), LOCT("Motion %d  |  (%.2f, %.2f)  |  %s"),
                i + 1, motion.posX, motion.posY,
                motion.clipName.empty() ? "<No Clip>" : motion.clipName.c_str());
            const bool open = ImGui::CollapsingHeader(
                header, ImGuiTreeNodeFlags_DefaultOpen);
            if (open) {
                drawMotion(motion, true);
            }
            if (open && ImGui::SmallButton(LOC("Duplicate"))) {
                duplicateIndex = i;
            }
            if (open) {
                ImGui::SameLine();
            }
            if (ImGui::SmallButton(LOC("Remove"))) {
                removeIndex = i;
            }
            ImGui::PopID();
        }
        if (duplicateIndex >= 0) {
            auto copy = state.blendTree2D.motions[static_cast<size_t>(duplicateIndex)];
            copy.posX += 0.1f;
            copy.posY += 0.1f;
            state.blendTree2D.motions.insert(
                state.blendTree2D.motions.begin() + duplicateIndex + 1, copy);
            MarkDirty(ctx);
        }
        if (removeIndex >= 0) {
            state.blendTree2D.motions.erase(
                state.blendTree2D.motions.begin() + removeIndex);
            MarkDirty(ctx);
        }
        if (ImGui::Button(LOC("+ Motion"))) {
            scene::BlendTreeMotion motion;
            if (animator.ClipCount() != 0) {
                motion.clipName = animator.ClipAt(0).name;
                motion.clipIndex = 0;
            }
            motion.posX = static_cast<float>(state.blendTree2D.motions.size());
            state.blendTree2D.motions.push_back(std::move(motion));
            MarkDirty(ctx);
        }
    }

    if (!animator.currentBlendWeights.empty()) {
        ImGui::SeparatorText(LOC("Runtime Weights"));
        for (const auto& [clipName, weight] : animator.currentBlendWeights) {
            char overlay[192]{};
            std::snprintf(
                overlay, sizeof(overlay), "%s  %.1f%%",
                clipName.c_str(), weight * 100.0f);
            ImGui::ProgressBar(weight, ImVec2(-1.0f, 0.0f), overlay);
        }
    }
}

} // namespace animgraph

void AnimationGraphPanel::DrawBlendTreeCanvas(
    EditorContext& ctx,
    scene::AnimatorComponent& animator,
    const std::string& instanceId)
{
    // Blend Tree を開いている間は DrawNodeCanvas が呼ばれないため、
    // 添字の解決はここでも行う (開いているステートが削除・リネームされた場合に追従する)。
    ResolveSelectionIndices(animator);

    if (m_openBlendTreeState < 0 || m_openBlendTreeState >= static_cast<int>(animator.states.size())) {
        m_openBlendTreeStateName.clear();
        m_openBlendTreeState = -1;
        m_selectedMotion = -1;
        return;
    }
    auto& state = animator.states[static_cast<std::size_t>(m_openBlendTreeState)];
    if (state.mode != scene::AnimationStateMode::BlendTree1D
        && state.mode != scene::AnimationStateMode::BlendTree2D) {
        m_openBlendTreeStateName.clear();
        m_openBlendTreeState = -1;
        m_selectedMotion = -1;
        return;
    }
    auto& motions = state.mode == scene::AnimationStateMode::BlendTree1D
        ? state.blendTree1D.motions : state.blendTree2D.motions;
    auto& positions = ctx.graphLayouts[instanceId].blendTreeMotionPositions[state.name];
    positions.resize(motions.size());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        if (positions[i].x == 0.0f && positions[i].y == 0.0f)
            positions[i] = { 160.0f + static_cast<float>(i % 3) * 280.0f,
                              50.0f + static_cast<float>(i / 3) * 230.0f };
    }

    ImGui::BeginChild("##BlendTreeGeneric", ImVec2(0.0f, 0.0f), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextColored({ 0.52f, 0.78f, 1.0f, 1.0f }, "%s",
        state.mode == scene::AnimationStateMode::BlendTree1D ? "Blend Tree 1D" : "Blend Tree 2D");
    ImGui::SameLine();
    if (state.mode == scene::AnimationStateMode::BlendTree1D) {
        ImGui::SetNextItemWidth(180.0f);
        DrawFloatParameterCombo(ctx, "Parameter", animator, state.blendTree1D.paramName);
    } else {
        ImGui::SetNextItemWidth(150.0f);
        DrawFloatParameterCombo(ctx, "Parameter X", animator, state.blendTree2D.paramX);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(150.0f);
        DrawFloatParameterCombo(ctx, "Parameter Y", animator, state.blendTree2D.paramY);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("+ Motion"))) {
        scene::BlendTreeMotion motion;
        if (animator.ClipCount() != 0) {
            motion.clipName = animator.ClipAt(0).name;
            motion.clipIndex = 0;
        }
        motions.push_back(std::move(motion));
        positions.push_back({ 160.0f, 50.0f });
        m_selectedMotion = static_cast<int>(motions.size()) - 1;
        MarkDirty(ctx);
    }
    ImGui::Separator();

    constexpr int ROOT_NODE_ID = 2000000;
    constexpr int ROOT_OUTPUT_ID = 2000002;
    constexpr int MOTION_NODE_BASE = 2010000;
    constexpr int MOTION_INPUT_BASE = 2020000;
    constexpr int MOTION_LINK_BASE = 2030000;
    GraphView view;
    GraphNodeView root;
    root.id = ROOT_NODE_ID;
    root.position = { -220.0f, 100.0f };
    root.title = "Blend Parameter";
    root.titleColor = IM_COL32(39, 112, 145, 255);
    root.backgroundColor = IM_COL32(34, 77, 98, 255);
    root.inputs = {};
    root.outputs.push_back({ ROOT_OUTPUT_ID, "MOTIONS", IM_COL32(104, 218, 255, 255),
                             IM_COL32(164, 240, 255, 255), GraphPinShape::TriangleFilled });
    root.drawBody = [&state, &animator]() {
        if (state.mode == scene::AnimationStateMode::BlendTree1D) {
            ImGui::Text("%s", state.blendTree1D.paramName.empty() ? LOCT("<Select Float Parameter>") : state.blendTree1D.paramName.c_str());
            ImGui::TextDisabled(LOCT("Raw %.3f"), animator.GetFloat(state.blendTree1D.paramName));
        } else {
            ImGui::Text("X: %s", state.blendTree2D.paramX.empty() ? LOCT("<none>") : state.blendTree2D.paramX.c_str());
            ImGui::Text("Y: %s", state.blendTree2D.paramY.empty() ? LOCT("<none>") : state.blendTree2D.paramY.c_str());
        }
    };
    view.nodes.push_back(std::move(root));

    for (int i = 0; i < static_cast<int>(motions.size()); ++i) {
        auto* motion = &motions[static_cast<std::size_t>(i)];
        GraphNodeView node;
        node.id = MOTION_NODE_BASE + i;
        node.position = positions[static_cast<std::size_t>(i)];
        node.title = "Motion " + std::to_string(i + 1);
        node.titleColor = m_selectedMotion == i ? IM_COL32(151, 103, 38, 255) : IM_COL32(72, 82, 98, 255);
        node.backgroundColor = IM_COL32(52, 58, 69, 255);
        node.outlineColor = m_selectedMotion == i ? IM_COL32(255, 198, 92, 255) : 0;
        node.outlineThickness = m_selectedMotion == i ? 2.5f : 0.0f;
        node.inputs.push_back({ MOTION_INPUT_BASE + i, "WEIGHT", IM_COL32(82, 164, 255, 255),
                                IM_COL32(132, 210, 255, 255), GraphPinShape::CircleFilled });
        node.drawBody = [this, &ctx, &animator, &state, motion]() {
            ImGui::SetNextItemWidth(220.0f);
            DrawAnimationSource(ctx, "Source", animator, motion->sourcePath);
            ImGui::SetNextItemWidth(220.0f);
            DrawClipCombo(ctx, "Clip", animator, motion->sourcePath, motion->clipName, motion->clipIndex);
            if (state.mode == scene::AnimationStateMode::BlendTree1D) {
                ImGui::SetNextItemWidth(110.0f);
                if (ImGui::DragFloat(LOC("Threshold"), &motion->threshold, 0.01f)) {
                    MarkDirty(ctx);
                }
            } else {
                ImGui::SetNextItemWidth(95.0f);
                if (ImGui::DragFloat("X", &motion->posX, 0.01f)) {
                    MarkDirty(ctx);
                }
                ImGui::SameLine();
                ImGui::SetNextItemWidth(95.0f);
                if (ImGui::DragFloat("Y", &motion->posY, 0.01f)) {
                    MarkDirty(ctx);
                }
            }
            ImGui::TextDisabled(LOCT("Speed %.2f | IK %.2f"), motion->speed, motion->ikWeight);
        };
        view.nodes.push_back(std::move(node));
        view.links.push_back({ MOTION_LINK_BASE + i, ROOT_OUTPUT_ID, MOTION_INPUT_BASE + i,
                               IM_COL32(104, 170, 210, 220), IM_COL32(140, 213, 255, 255),
                               IM_COL32(255, 224, 125, 255), GraphLinkPattern::Solid,
                               -1.0f, -1.0f, -1.0f, -1.0f, 7.0f });
    }

    m_graphCanvas.SetZoom(m_canvasZoom);
    GraphCanvas::Config config;
    config.id = "##BlendTreeGenericCanvas";
    config.showMiniMap = true;
    config.showGrid = true;
    config.editable = CanEditAnimationGraph(ctx);
    const GraphInteraction interaction = m_graphCanvas.Draw(view, config);
    m_canvasZoom = m_graphCanvas.Zoom();

    if (interaction.selectionChanged) {
        m_selectedMotion = -1;
        if (!interaction.selectedNodes.empty()) {
            const int id = interaction.selectedNodes.front();
            if (id >= MOTION_NODE_BASE && id < MOTION_NODE_BASE + static_cast<int>(motions.size())) {
                m_selectedMotion = id - MOTION_NODE_BASE;
            }
        }
    }
    for (const auto& move : interaction.movedNodes) {
        if (move.nodeId >= MOTION_NODE_BASE && move.nodeId < MOTION_NODE_BASE + static_cast<int>(positions.size())) {
            positions[static_cast<std::size_t>(move.nodeId - MOTION_NODE_BASE)] = move.position;
            MarkDirty(ctx);
        }
    }

    int pendingDelete = -1;
    int pendingDuplicate = -1;
    if (interaction.deleteRequested) {
        pendingDelete = m_selectedMotion;
    }
    if (interaction.duplicateRequested) {
        pendingDuplicate = m_selectedMotion;
    }
    if (interaction.nodeContextMenuRequested) {
        const int id = interaction.contextMenuNode;
        if (id >= MOTION_NODE_BASE && id < MOTION_NODE_BASE + static_cast<int>(motions.size())) {
            m_selectedMotion = id - MOTION_NODE_BASE;
            ImGui::OpenPopup("##BlendGenericMotionMenu");
        }
    }
    if (ImGui::BeginPopup("##BlendGenericMotionMenu")) {
        if (ImGui::MenuItem(LOC("Duplicate"))) {
            pendingDuplicate = m_selectedMotion;
        }
        if (ImGui::MenuItem(LOC("Delete"))) {
            pendingDelete = m_selectedMotion;
        }
        ImGui::EndPopup();
    }
    if (interaction.contextMenuRequested) {
        ImGui::OpenPopup("##BlendGenericCanvasMenu");
    }
    if (ImGui::BeginPopup("##BlendGenericCanvasMenu")) {
        if (ImGui::MenuItem(LOC("+ New Motion"))) {
            scene::BlendTreeMotion motion;
            motions.push_back(std::move(motion));
            positions.push_back(interaction.contextSpawnPosition);
            m_selectedMotion = static_cast<int>(motions.size()) - 1;
            MarkDirty(ctx);
        }
        if (ImGui::MenuItem(LOC("Back to Base Layer"))) {
            m_openBlendTreeStateName.clear();
            m_openBlendTreeState = -1;
            m_selectedMotion = -1;
            m_graphCanvas.ResetView();
        }
        ImGui::EndPopup();
    }
    if (interaction.assetDropped) {
        const std::string path = NormalizeAssetPath(interaction.droppedAssetPath);
        // .anim もここで受ける。ブレンドツリーの各モーションは 1 クリップなので、
        // むしろ .anim が本来の指定形。以前は弾いていたため、クリップを落としても
        // Motion が生えなかった。
        if (IsAnimationSourceAsset(path)) {
            scene::BlendTreeMotion motion;
            motion.sourcePath = path;
            motions.push_back(std::move(motion));
            positions.push_back(interaction.dropPosition);
            m_selectedMotion = static_cast<int>(motions.size()) - 1;
            MarkDirty(ctx);
        }
    }
    if (pendingDuplicate >= 0 && pendingDuplicate < static_cast<int>(motions.size())) {
        motions.insert(motions.begin() + pendingDuplicate + 1, motions[static_cast<std::size_t>(pendingDuplicate)]);
        positions.insert(positions.begin() + pendingDuplicate + 1, positions[static_cast<std::size_t>(pendingDuplicate)] + ImVec2(40.0f, 40.0f));
        m_selectedMotion = pendingDuplicate + 1;
        MarkDirty(ctx);
    }
    if (pendingDelete >= 0 && pendingDelete < static_cast<int>(motions.size())) {
        motions.erase(motions.begin() + pendingDelete);
        positions.erase(positions.begin() + pendingDelete);
        m_selectedMotion = -1;
        MarkDirty(ctx);
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor
