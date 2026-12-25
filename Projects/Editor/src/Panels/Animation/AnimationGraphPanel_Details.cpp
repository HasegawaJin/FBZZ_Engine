/// @file    AnimationGraphPanel_Details.cpp
/// @brief   選択中のステート・遷移の詳細エディター (Inspector 連携を含む)。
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

const char* ConditionOpName(scene::ConditionOp op)
{
    static constexpr const char* NAMES[] = { "Greater", "Less", "Equal", "NotEqual", "True", "False" };
    return NAMES[std::clamp(static_cast<int>(op), 0, 5)];
}

/// @note 単一 Clip ステートの Length を返す。BlendTree は実行時 Weight 依存のため 0 を返す。
float GetStateClipLength(const scene::AnimatorComponent& animator,
                         const scene::AnimationState* state)
{
    if (!state || state->mode != scene::AnimationStateMode::Clip) {
        return 0.0f;
    }
    return GetClipLength(
        animator, state->sourcePath, state->clipName, state->clipIndex);
}

/// @note Unity の Transition Preview と同様に、遷移元・遷移先・ブレンド区間を時間軸で表示する。
/// @note 数値だけでは Clip Length に対する Duration の大きさを判断しづらいため、時間軸で見せる。
void DrawTransitionTimeline(const scene::AnimatorComponent& animator,
                            const scene::AnimationState* sourceState,
                            const scene::AnimationState* destinationState,
                            const scene::AnimationTransition& transition,
                            float sourceLength,
                            float destinationLength)
{
    const float displaySourceLength = sourceLength > 0.0f ? sourceLength : 1.0f;
    const float displayDestinationLength =
        destinationLength > 0.0f ? destinationLength : displaySourceLength;
    const float blendSeconds = transition.fixedDuration
        ? transition.transitionDuration
        : transition.transitionDuration * displaySourceLength;
    const float transitionStart = transition.hasExitTime
        ? transition.exitTime * displaySourceLength
        : (std::max)(displaySourceLength - blendSeconds, 0.0f);
    const float destinationStart = transitionStart;
    const float timelineLength = (std::max)(
        (std::max)(displaySourceLength, transitionStart + blendSeconds),
        destinationStart + displayDestinationLength);

    ImGui::SeparatorText(LOC("Transition Preview"));
    const float width = (std::max)(ImGui::GetContentRegionAvail().x, 220.0f);
    constexpr float HEIGHT = 94.0f;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##TransitionTimeline", ImVec2(width, HEIGHT));

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    const ImVec2 max(origin.x + width, origin.y + HEIGHT);
    drawList->AddRectFilled(origin, max, IM_COL32(27, 30, 35, 255), 4.0f);
    drawList->AddRect(origin, max, IM_COL32(76, 83, 94, 255), 4.0f);

    constexpr float LABEL_WIDTH = 54.0f;
    constexpr float RIGHT_PADDING = 10.0f;
    const float trackLeft = origin.x + LABEL_WIDTH;
    const float trackWidth = (std::max)(width - LABEL_WIDTH - RIGHT_PADDING, 1.0f);
    const auto timeToX = [&](float seconds) {
        return trackLeft +
            std::clamp(seconds / (std::max)(timelineLength, 0.0001f), 0.0f, 1.0f) *
                trackWidth;
    };

    drawList->AddText(
        ImVec2(origin.x + 8.0f, origin.y + 20.0f),
        IM_COL32(155, 188, 235, 255), "Source");
    drawList->AddText(
        ImVec2(origin.x + 8.0f, origin.y + 54.0f),
        IM_COL32(242, 177, 96, 255), "Dest");

    const ImVec2 sourceMin(trackLeft, origin.y + 18.0f);
    const ImVec2 sourceMax(timeToX(displaySourceLength), origin.y + 38.0f);
    const ImVec2 destinationMin(timeToX(destinationStart), origin.y + 52.0f);
    const ImVec2 destinationMax(
        timeToX(destinationStart + displayDestinationLength), origin.y + 72.0f);
    drawList->AddRectFilled(
        sourceMin, sourceMax, IM_COL32(67, 122, 190, 255), 3.0f);
    drawList->AddRectFilled(
        destinationMin, destinationMax, IM_COL32(202, 126, 53, 255), 3.0f);
    if (sourceState && sourceMax.x - sourceMin.x > 48.0f)
        drawList->AddText(
            ImVec2(sourceMin.x + 6.0f, sourceMin.y + 2.0f),
            IM_COL32(235, 242, 252, 255), sourceState->name.c_str());
    if (destinationState && destinationMax.x - destinationMin.x > 48.0f)
        drawList->AddText(
            ImVec2(destinationMin.x + 6.0f, destinationMin.y + 2.0f),
            IM_COL32(255, 241, 220, 255), destinationState->name.c_str());

    const float blendStartX = timeToX(transitionStart);
    const float blendEndX = timeToX(transitionStart + blendSeconds);
    drawList->AddRectFilled(
        ImVec2(blendStartX, origin.y + 15.0f),
        ImVec2(blendEndX, origin.y + 75.0f),
        IM_COL32(230, 210, 105, 52));
    drawList->AddLine(
        ImVec2(blendStartX, origin.y + 13.0f),
        ImVec2(blendStartX, origin.y + 78.0f),
        IM_COL32(244, 214, 104, 255), 2.0f);
    drawList->AddLine(
        ImVec2(blendEndX, origin.y + 13.0f),
        ImVec2(blendEndX, origin.y + 78.0f),
        IM_COL32(244, 214, 104, 180), 1.0f);

    if (sourceState && destinationState &&
        animator.currentStateName == sourceState->name &&
        animator.blendToState == destinationState->name) {
        const float runtimeTime =
            transitionStart + blendSeconds * std::clamp(animator.blendWeight, 0.0f, 1.0f);
        const float runtimeX = timeToX(runtimeTime);
        drawList->AddLine(
            ImVec2(runtimeX, origin.y + 8.0f),
            ImVec2(runtimeX, origin.y + 82.0f),
            IM_COL32(245, 245, 245, 255), 2.0f);
    }

    char durationText[96]{};
    std::snprintf(
        durationText, sizeof(durationText),
        LOCT("Blend %.3f s  |  Timeline %.3f s"), blendSeconds, timelineLength);
    drawList->AddText(
        ImVec2(trackLeft, origin.y + 78.0f),
        IM_COL32(166, 172, 182, 255), durationText);

    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s", LOCT("Blue: source clip\nOrange: destination clip\nYellow: transition blend"));
    }
}

} // namespace

static void DrawTransitionEditor(EditorContext& ctx,
                                 scene::AnimatorComponent& animator,
                                 const scene::AnimationState* sourceState,
                                 scene::AnimationTransition& transition);

/// @note 選択中ステートの名前を編集する欄。
/// @note 名前は遷移 (toStateName)・defaultStateName・ノード配置マップのキーそのものなので、
/// @note 打鍵のたびに改名すると中間状態で参照を張り替え続ける。
/// @note Enter かフォーカスを外したときだけ確定する。
/// @note ownerKey: ctx.graphLayouts のキー (GameObject なら instanceId、アセットなら .animcontroller パス)。
static void DrawStateNameField(EditorContext& ctx,
                               scene::AnimatorComponent& animator,
                               scene::AnimationState& state,
                               int stateIndex,
                               const std::string& ownerKey,
                               const std::string& layerName)
{
    // 編集中テキストは「確定するまで state.name と食い違う」ため、フレームを跨いで持つ。
    // 対象が変わったら (別ステート選択・別グラフ・改名確定後) 必ず貼り直す。
    auto& editingKey = ctx.animationGraphEdit.nameEditKey;
    auto& editError = ctx.animationGraphEdit.nameEditError;
    auto& nameBuffer = ctx.animationGraphEdit.nameBuffer;

    const std::string key = ownerKey + "|" + layerName + "|" + state.name;
    if (editingKey != key) {
        editingKey = key;
        editError.clear();
        std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", state.name.c_str());
    }

    const bool allowEditing = CanEditAnimationGraph(ctx);
    ImGui::BeginDisabled(!allowEditing);
    ImGui::SetNextItemWidth(-1.0f);
    // EnterReturnsTrue と IsItemDeactivatedAfterEdit の両方を確定条件にする
    // (Enter だけだと、他の欄へ移ったとき「打ったのに変わらない」)。
    // AutoSelectAll は付けない — 語尾だけ直す操作ができなくなる。
    const bool submitted = ImGui::InputText(
        LOC("Name##state_name"), nameBuffer, sizeof(nameBuffer),
        ImGuiInputTextFlags_EnterReturnsTrue);
    const bool committed = submitted || ImGui::IsItemDeactivatedAfterEdit();
    ImGui::EndDisabled();

    // 弾いた理由は必ず出す。無言で元の名前へ戻ると原因が何も残らない。
    if (!editError.empty()) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", editError.c_str());
    }

    if (!committed || !allowEditing) {
        return;
    }

    const std::string oldName = state.name;
    const std::string newName = nameBuffer;
    if (newName == oldName) {
        editError.clear();
        return;
    }

    if (newName.empty()) {
        editError = LOCT("Name cannot be empty.");
        return;
    }
    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        if (i != stateIndex && animator.states[static_cast<std::size_t>(i)].name == newName) {
            editError = LOCT("A state with this name already exists: ") + newName;
            return;
        }
    }

    if (RenameStateInGraph(ctx, animator, stateIndex, oldName, newName, ownerKey)) {
        editError.clear();
    }
}

static bool DrawAnimationGraphDetails(EditorContext& ctx,
                                       scene::AnimatorComponent& animator,
                                       const std::string& ownerKey)
{
    auto& selection = ctx.animationGraphSelection;
    if (selection.type == EditorContext::AnimationGraphSelection::Type::None) {
        return false;
    }

    const bool isTransitionSelection =
        selection.type == EditorContext::AnimationGraphSelection::Type::Transition ||
        selection.type ==
            EditorContext::AnimationGraphSelection::Type::AnyStateTransition;
    ImGui::TextUnformatted(
        isTransitionSelection ? LOCT("Transition Inspector") : LOCT("Animation Details"));
    // 複数選択中であることを必ず出す: 編集できるのはプライマリ 1 件だけだが Delete は選択全部に
    // 効くため、件数を隠すと「1 個選んだつもりで複数消えた」ように見える。
    if (selection.type == EditorContext::AnimationGraphSelection::Type::State &&
        selection.selectedCount > 1) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           LOCT("%d states selected - editing the primary one"),
                           selection.selectedCount);
    }
    ImGui::Separator();

    if (selection.type == EditorContext::AnimationGraphSelection::Type::BlendTreeMotion) {
        if (selection.stateIndex < 0 ||
            selection.stateIndex >= static_cast<int>(animator.states.size())) {
            ClearAnimationGraphSelection(ctx);
            return false;
        }

        auto& state = animator.states[static_cast<size_t>(selection.stateIndex)];
        const bool is1D = state.mode == scene::AnimationStateMode::BlendTree1D;
        const bool is2D = state.mode == scene::AnimationStateMode::BlendTree2D;
        if ((!is1D && !is2D) || selection.motionIndex < 0) {
            ClearAnimationGraphSelection(ctx);
            return false;
        }

        auto& motions = is1D ? state.blendTree1D.motions : state.blendTree2D.motions;
        if (selection.motionIndex >= static_cast<int>(motions.size())) {
            ClearAnimationGraphSelection(ctx);
            return false;
        }

        ImGui::Text(LOCT("Motion %d"), selection.motionIndex + 1);
        ImGui::TextDisabled(LOCT("State: %s"), state.name.c_str());
        ImGui::SeparatorText(is1D ? LOCT("Blend Tree 1D Motion") : LOCT("Blend Tree 2D Motion"));

        auto& motion = motions[static_cast<size_t>(selection.motionIndex)];
        DrawAnimationSource(ctx, "Source##motion", animator, motion.sourcePath);
        DrawClipCombo(
            ctx,
            "Clip##motion",
            animator,
            motion.sourcePath,
            motion.clipName,
            motion.clipIndex);

        if (is1D) {
            ImGui::SetNextItemWidth(140.0f);
            if (ImGui::DragFloat(LOC("Threshold##motion"), &motion.threshold, 0.01f)) {
                MarkDirty(ctx);
            }
        } else {
            ImGui::SetNextItemWidth(95.0f);
            if (ImGui::DragFloat("X##motion", &motion.posX, 0.01f)) {
                MarkDirty(ctx);
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(95.0f);
            if (ImGui::DragFloat("Y##motion", &motion.posY, 0.01f)) {
                MarkDirty(ctx);
            }
        }

        ImGui::SetNextItemWidth(140.0f);
        if (ImGui::DragFloat(LOC("Motion Speed##motion"), &motion.speed, 0.01f, -10.0f, 10.0f)) {
            MarkDirty(ctx);
        }
        if (ImGui::DragFloat(LOC("Motion IK##motion"), &motion.ikWeight, 0.01f, 0.0f, 1.0f)) {
            MarkDirty(ctx);
        }
        return true;
    }

    if (selection.type == EditorContext::AnimationGraphSelection::Type::State) {
        if (selection.stateIndex < 0 ||
            selection.stateIndex >= static_cast<int>(animator.states.size())) {
            ClearAnimationGraphSelection(ctx);
            return false;
        }
        auto& state = animator.states[static_cast<size_t>(selection.stateIndex)];
        ImGui::TextUnformatted(LOCT("Animation Node"));
        ImGui::TextDisabled("%s", LOCT("State Node"));
        DrawStateNameField(
            ctx, animator, state, selection.stateIndex, ownerKey, selection.layerName);
        DrawBlendTreeEditor(ctx, animator, state);
        if (state.mode == scene::AnimationStateMode::Clip && state.sourcePath.empty()) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                               "%s", LOCT("Empty Node - attach an .anim in Animation (.anim)."));
        }
        ImGui::SeparatorText(LOC("State Settings"));
        if (ImGui::DragFloat(LOC("IK Weight##det"), &state.ikWeight, 0.01f, 0.0f, 1.0f)) {
            MarkDirty(ctx);
        }
        if (ImGui::DragFloat(LOC("Speed##det"), &state.speed, 0.01f, -10.0f, 10.0f)) {
            MarkDirty(ctx);
        }
        if (ImGui::Checkbox(LOC("Loop##det"), &state.loop)) {
            MarkDirty(ctx);
        }
        // クリップ側の Loop Time と食い違っているときだけ、その旨を出す。
        // 実行時の権威は State なので、FBX 側を変えても既存ステートは自動では変わらない。
        if (state.mode == scene::AnimationStateMode::Clip) {
            if (const asset::AnimationClip* clip =
                    FindClip(animator, state.sourcePath, state.clipName, state.clipIndex)) {
                if (clip->loop != state.loop) {
                    ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                                       LOCT("Clip Loop Time is %s"),
                                       clip->loop ? LOCT("ON") : LOCT("OFF"));
                    ImGui::SameLine();
                    if (ImGui::SmallButton(LOC("Use Clip"))) {
                        state.loop = clip->loop;
                        MarkDirty(ctx);
                    }
                }
            }
        }
        return true;
    }

    if (selection.type == EditorContext::AnimationGraphSelection::Type::AnyState) {
        widgets::NoteText(LOCT("Any State transitions are created by dragging From to a state."));
        return true;
    }

    if (selection.type == EditorContext::AnimationGraphSelection::Type::AnyStateTransition) {
        if (selection.transitionIndex < 0 ||
            selection.transitionIndex >= static_cast<int>(animator.anyStateTransitions.size())) {
            ClearAnimationGraphSelection(ctx);
            return false;
        }
        ImGui::TextUnformatted(LOCT("Any State Transition"));
        DrawTransitionEditor(
            ctx,
            animator,
            nullptr,
            animator.anyStateTransitions[static_cast<size_t>(selection.transitionIndex)]);
        return true;
    }

    if (selection.type != EditorContext::AnimationGraphSelection::Type::Transition ||
        selection.stateIndex < 0 ||
        selection.stateIndex >= static_cast<int>(animator.states.size())) {
        ClearAnimationGraphSelection(ctx);
        return false;
    }

    auto& state = animator.states[static_cast<size_t>(selection.stateIndex)];
    if (selection.transitionIndex < 0 ||
        selection.transitionIndex >= static_cast<int>(state.transitions.size())) {
        ClearAnimationGraphSelection(ctx);
        return false;
    }

    auto& transition = state.transitions[static_cast<size_t>(selection.transitionIndex)];
    ImGui::Text("%s -> %s", state.name.c_str(), transition.toStateName.c_str());
    DrawTransitionEditor(ctx, animator, &state, transition);
    return true;
}

bool DrawAnimationGraphInspector(EditorContext& ctx, scene::GameObject& gameObject)
{
    auto& selection = ctx.animationGraphSelection;
    if (selection.entityId != gameObject.GetID()) {
        return false;
    }
    auto* animator = gameObject.GetComponent<scene::AnimatorComponent>();
    if (animator == nullptr) {
        return false;
    }
    // selection.stateIndex はグラフごとの添字。パネルと同じレイヤーへ差し替えて解決する:
    // 差し替えずに描くと、上半身レイヤーのステートを選んだのに Base Layer の同じ添字の
    // ステートを編集してしまう。
    LayerGraphScope layerScope(*animator, selection.layerName);
    // ownerKey は ctx.graphLayouts のキー。パネルが DrawNodeCanvas へ渡すものと同じにする。
    return DrawAnimationGraphDetails(ctx, *animator, gameObject.instanceId);
}

bool DrawAnimationGraphAssetInspector(EditorContext& ctx)
{
    if (!ctx.animationControllerEditor ||
        ctx.animationGraphSelection.assetPath != ctx.animationControllerEditorPath) {
        return false;
    }
    LayerGraphScope layerScope(*ctx.animationControllerEditor,
                               ctx.animationGraphSelection.layerName);
    return DrawAnimationGraphDetails(
        ctx, *ctx.animationControllerEditor, ctx.animationControllerEditorPath);
}

static void DrawTransitionEditor(EditorContext& ctx,
                                 scene::AnimatorComponent& animator,
                                 const scene::AnimationState* sourceState,
                                 scene::AnimationTransition& transition)
{
    std::vector<const char*> stateNames;
    stateNames.reserve(animator.states.size());
    int toIndex = 0;
    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        stateNames.push_back(animator.states[static_cast<size_t>(i)].name.c_str());
        if (animator.states[static_cast<size_t>(i)].name == transition.toStateName) {
            toIndex = i;
        }
    }

    ImGui::SeparatorText(LOC("Transition"));
    ImGui::SetNextItemWidth(180.0f);
    if (!stateNames.empty() &&
        ImGui::Combo(LOC("To State"), &toIndex, stateNames.data(), static_cast<int>(stateNames.size()))) {
        transition.toStateName = stateNames[static_cast<size_t>(toIndex)];
        MarkDirty(ctx);
    }

    const scene::AnimationState* destinationState = nullptr;
    if (toIndex >= 0 && toIndex < static_cast<int>(animator.states.size())) {
        destinationState = &animator.states[static_cast<size_t>(toIndex)];
    }
    const float sourceLength = GetStateClipLength(animator, sourceState);
    const float destinationLength =
        GetStateClipLength(animator, destinationState);

    DrawTransitionTimeline(
        animator,
        sourceState,
        destinationState,
        transition,
        sourceLength,
        destinationLength);

    ImGui::SeparatorText(LOC("Settings"));
    if (ImGui::Checkbox(LOC("Interrupt Active Blend"), &transition.interruptActiveBlend)) {
        MarkDirty(ctx);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", LOCT("The base skeletal clip can leave the active blend's destination.\nThe current blended pose becomes the new source for in-place clips without events or property tracks."));
    }
    if (ImGui::Checkbox(LOC("Has Exit Time"), &transition.hasExitTime)) {
        MarkDirty(ctx);
    }
    ImGui::BeginDisabled(!transition.hasExitTime);
    ImGui::SetNextItemWidth(140.0f);
    if (ImGui::DragFloat(
            LOC("Exit Time"), &transition.exitTime, 0.01f, 0.0f, 1.0f, "%.3f")) {
        MarkDirty(ctx);
    }
    ImGui::EndDisabled();

    if (sourceLength > 0.0f) {
        ImGui::TextDisabled(LOCT("Source Clip Length: %.3f s"), sourceLength);
    } else {
        widgets::NoteText(LOCT("Source Clip Length: Blend Tree / unavailable"));
    }
    if (destinationLength > 0.0f)
        ImGui::TextDisabled(
            LOCT("Destination Clip Length: %.3f s"), destinationLength);
    else
        widgets::NoteText(LOCT("Destination Clip Length: Blend Tree / unavailable"));

    if (ImGui::Checkbox(LOC("Fixed Duration"), &transition.fixedDuration)) {
        MarkDirty(ctx);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip(
            "%s", LOCT("Enabled: seconds\nDisabled: normalized fraction of the source Clip Length"));
    if (!sourceState && !transition.fixedDuration) {
        ImGui::TextColored(
            ImVec4(1.0f, 0.68f, 0.25f, 1.0f),
            LOCT("Any State has no source Length. Use Fixed Duration."));
    }

    ImGui::SetNextItemWidth(140.0f);
    if (transition.fixedDuration) {
        if (ImGui::DragFloat(
                LOC("Transition Duration (s)"),
                &transition.transitionDuration, 0.01f, 0.0f, 5.0f)) {
            MarkDirty(ctx);
        }
    } else {
        if (ImGui::DragFloat(
                LOC("Transition Duration"),
                &transition.transitionDuration, 0.01f, 0.0f, 2.0f)) {
            MarkDirty(ctx);
        }
        const float effectiveSeconds =
            sourceLength > 0.0f
                ? sourceLength * transition.transitionDuration
                : 0.0f;
        if (sourceLength > 0.0f)
            ImGui::TextDisabled(
                LOCT("Normalized: %.1f%% | Effective Blend: %.3f s"),
                transition.transitionDuration * 100.0f,
                effectiveSeconds);
        else
            ImGui::TextDisabled(
                LOCT("Normalized: %.1f%% | Effective Blend unavailable"),
                transition.transitionDuration * 100.0f);
    }

    ImGui::SeparatorText(LOC("Conditions"));
    static constexpr const char* OP_NAMES[] = { "Greater", "Less", "Equal", "NotEqual", "True", "False" };

    int removeIndex = -1;
    for (int i = 0; i < static_cast<int>(transition.conditions.size()); ++i) {
        auto& condition = transition.conditions[static_cast<size_t>(i)];
        ImGui::PushID(i);

        // 見つからないときに 0 番へ丸めない: 以前は paramIndex の初期値が 0 だったため、消した/改名した
        // 条件が «parameters[0] にバインドされている» 顔で表示され、実行時は遷移が永久に発火せず
        // グラフ上は正しく見えるのに動かない壊れ方になっていた。解決できない参照はそのまま見せる。
        const bool paramMissing = !HasParameter(animator, condition.paramName);
        std::string paramPreview = condition.paramName.empty()
            ? std::string("<none>")
            : (paramMissing ? "<missing> " + condition.paramName : condition.paramName);

        ImGui::SetNextItemWidth(150.0f);
        if (animator.parameters.empty()) {
            ImGui::TextDisabled("%s", LOCT("No parameter"));
        } else {
            if (paramMissing) {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorTheme::Color(ThemeColor::Danger));
            }
            if (ImGui::BeginCombo("##Param", paramPreview.c_str())) {
                for (const auto& parameter : animator.parameters) {
                    const bool selected = parameter.name == condition.paramName;
                    if (ImGui::Selectable(parameter.name.c_str(), selected) && !selected) {
                        condition.paramName = parameter.name;
                        MarkDirty(ctx);
                    }
                }
                ImGui::EndCombo();
            }
            if (paramMissing) {
                ImGui::PopStyleColor();
            }
            if (paramMissing && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(
                    LOCT("Parameter '%s' does not exist. This condition is never evaluated at runtime,\n"
                         "so the transition never fires. Reconnect it to an existing parameter here"),
                    condition.paramName.c_str());
        }
        ImGui::SameLine();

        int opIndex = static_cast<int>(condition.op);
        ImGui::SetNextItemWidth(110.0f);
        if (widgets::ItemCombo("##Op", &opIndex, OP_NAMES, 6)) {
            condition.op = static_cast<scene::ConditionOp>(opIndex);
            MarkDirty(ctx);
        }
        ImGui::SameLine();

        if (IsFloatCondition(condition.op)) {
            ImGui::SetNextItemWidth(90.0f);
            if (ImGui::DragFloat("##Threshold", &condition.threshold, 0.01f)) {
                MarkDirty(ctx);
            }
            ImGui::SameLine();
        } else {
            ImGui::TextDisabled("%s", ConditionOpName(condition.op));
            ImGui::SameLine();
        }

        if (ImGui::SmallButton("x")) {
            removeIndex = i;
        }
        ImGui::PopID();
    }

    if (removeIndex >= 0) {
        transition.conditions.erase(transition.conditions.begin() + removeIndex);
        MarkDirty(ctx);
    }

    if (ImGui::Button(LOC("+ Condition"))) {
        scene::AnimatorCondition condition;
        if (!animator.parameters.empty()) {
            condition.paramName = animator.parameters.front().name;
        }
        transition.conditions.push_back(std::move(condition));
        MarkDirty(ctx);
    }
}

} // namespace fbzz::editor
