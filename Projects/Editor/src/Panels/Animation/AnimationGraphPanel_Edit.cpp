/// @file    AnimationGraphPanel_Edit.cpp
/// @brief   Animation Graph のステート・遷移・レイヤーの編集操作 (追加・複製・削除・改名・整列)。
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

std::string MakeUniqueStateName(const scene::AnimatorComponent& animator, const char* baseName)
{
    const std::string base = (baseName && baseName[0] != '\0') ? baseName : "NewState";
    auto exists = [&](const std::string& name) {
        return std::any_of(animator.states.begin(), animator.states.end(),
            [&](const scene::AnimationState& state) { return state.name == name; });
    };

    if (!exists(base)) {
        return base;
    }
    for (int i = 1; i < 10000; ++i) {
        std::string candidate = base + std::to_string(i);
        if (!exists(candidate)) {
            return candidate;
        }
    }
    return base + "_";
}

} // namespace

namespace animgraph {

/// @note ステート名の変更をグラフデータ全体へ波及させる。名前は states[].name だけでなく
/// @note 遷移 (toStateName)・defaultStateName・ノード配置マップのキーでもあり、リネームの入口も
/// @note 2 つあるので、張り替えの責務を 1 箇所へ集める。
/// @note パネル固有の選択追従は呼び出し側の仕事として分ける。
/// @note 戻り値: 実際に改名したら true。空名・重複名・添字範囲外は何もせず false。
bool RenameStateInGraph(EditorContext& ctx,
                        scene::AnimatorComponent& animator,
                        int stateIndex,
                        const std::string& oldName,
                        const std::string& newName,
                        const std::string& instanceId)
{
    if (stateIndex < 0 || stateIndex >= static_cast<int>(animator.states.size())) {
        return false;
    }
    if (newName.empty() || oldName == newName) {
        return false;
    }

    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        if (i != stateIndex && animator.states[static_cast<std::size_t>(i)].name == newName) {
            return false;
        }
    }

    animator.states[static_cast<std::size_t>(stateIndex)].name = newName;
    for (auto& state : animator.states) {
        for (auto& transition : state.transitions) {
            if (transition.toStateName == oldName) {
                transition.toStateName = newName;
            }
        }
    }
    for (auto& transition : animator.anyStateTransitions)
        if (transition.toStateName == oldName) {
            transition.toStateName = newName;
        }

    if (animator.defaultStateName == oldName) {
        animator.defaultStateName = newName;
    }
    if (animator.currentStateName == oldName) {
        animator.currentStateName = newName;
    }
    if (animator.blendToState == oldName) {
        animator.blendToState = newName;
    }

    auto& positions = ctx.graphLayouts[instanceId].nodePositions;
    if (auto it = positions.find(oldName); it != positions.end()) {
        const ImVec2 renamedPosition = it->second;
        positions.erase(it);
        positions[newName] = renamedPosition;
    }
    auto& blendPositions = ctx.graphLayouts[instanceId].blendTreeMotionPositions;
    if (auto it = blendPositions.find(oldName); it != blendPositions.end()) {
        auto renamedPositions = std::move(it->second);
        blendPositions.erase(it);
        blendPositions[newName] = std::move(renamedPositions);
    }

    // グラフパネルは「名前で覚えている選択」を持つので、Inspector から改名したときは
    // その追従を依頼する。放置すると次フレームの ResolveSelectionIndices が
    // 旧名を「消えたステート」と判定し、改名した瞬間に選択が外れる。
    ctx.requests.Post(request::AnimationGraphStateRenamed{ oldName, newName });

    MarkDirty(ctx);
    return true;
}

} // namespace animgraph

void AnimationGraphPanel::AddState(EditorContext& ctx, scene::AnimatorComponent& animator, const char* baseName)
{
    scene::AnimationState state;
    state.name = MakeUniqueStateName(animator, baseName);
    if (animator.defaultStateName.empty()) {
        animator.defaultStateName = state.name;
    }
    // 空 Node はアニメーションを自動割り当てしない。勝手に選ぶと、Inspector で設定する前に
    // 意図しない .anim を再生してしまう。
    state.sourcePath.clear();
    state.clipName.clear();
    state.clipIndex = -1;
    animator.states.push_back(std::move(state));
    SelectStateByName(animator, animator.states.back().name);
    MarkDirty(ctx);
}

void AnimationGraphPanel::AddStateAt(EditorContext& ctx,
                                     scene::AnimatorComponent& animator,
                                     const char* baseName,
                                     const std::string& instanceId,
                                     float spawnX,
                                     float spawnY)
{
    scene::AnimationState state;
    state.name = MakeUniqueStateName(animator, baseName);
    if (animator.defaultStateName.empty()) {
        animator.defaultStateName = state.name;
    }
    // 右クリック作成もツールバー作成と同じ空 Node にする。
    state.sourcePath.clear();
    state.clipName.clear();
    state.clipIndex = -1;
    // 生成前に位置を確定しておくことで、デフォルトのグリッド整列配置を経由せず即カーソル位置へ出す。
    ctx.graphLayouts[instanceId].nodePositions[state.name] = ImVec2(spawnX, spawnY);
    const std::string createdName = state.name;
    animator.states.push_back(std::move(state));
    // 作った直後はそれだけを選択し、キャンバスのハイライトも合わせる。
    SelectStateByName(animator, createdName);
    MarkDirty(ctx);
}

void AnimationGraphPanel::DuplicateState(EditorContext& ctx,
                                         scene::AnimatorComponent& animator,
                                         int stateIndex,
                                         const std::string& instanceId)
{
    if (stateIndex < 0 || stateIndex >= static_cast<int>(animator.states.size())) {
        return;
    }
    const auto& source = animator.states[static_cast<size_t>(stateIndex)];
    scene::AnimationState copied = source;
    copied.name = MakeUniqueStateName(animator, (source.name + "_Copy").c_str());

    // AutoLayout で全ノードを並べ直すと手作業のレイアウトが失われるため、Unity と同じく
    // 複製元の右下へずらして置くだけに留める。
    auto& positions = ctx.graphLayouts[instanceId].nodePositions;
    ImVec2 spawn(80.0f, 80.0f);
    if (const auto it = positions.find(source.name); it != positions.end()) {
        spawn = ImVec2(it->second.x + 44.0f, it->second.y + 44.0f);
    }
    positions[copied.name] = spawn;

    const std::string copiedName = copied.name;
    animator.states.push_back(std::move(copied));
    SelectStateByName(animator, copiedName);
    MarkDirty(ctx);
}

void AnimationGraphPanel::AddTransition(EditorContext& ctx,
                                        scene::AnimatorComponent& animator,
                                        int fromStateIndex,
                                        int toStateIndex)
{
    if (fromStateIndex < 0 || fromStateIndex >= static_cast<int>(animator.states.size())) {
        return;
    }
    if (toStateIndex < 0 || toStateIndex >= static_cast<int>(animator.states.size())) {
        return;
    }

    auto& fromState = animator.states[static_cast<size_t>(fromStateIndex)];
    const auto& toState = animator.states[static_cast<size_t>(toStateIndex)];
    for (const auto& transition : fromState.transitions) {
        if (transition.toStateName == toState.name) {
            return;
        }
    }

    scene::AnimationTransition transition;
    transition.toStateName = toState.name;
    fromState.transitions.push_back(std::move(transition));
    // 作った遷移を選択状態にする。起点は名前で覚える (添字は次フレームに解決される)。
    m_selectedStateNames.clear();
    m_selectedKind = NodeKind::None;
    m_selectedLink = { fromStateIndex, static_cast<int>(fromState.transitions.size()) - 1 };
    m_selectedLinkKind = NodeKind::State;
    m_selectedLinkFromName = fromState.name;
    m_graphCanvas.ClearSelection();
    MarkDirty(ctx);
}

void AnimationGraphPanel::AutoLayoutStates(EditorContext& ctx,
                                           scene::AnimatorComponent& animator,
                                           const std::string& instanceId)
{
    // 整列そのものは共有実装 (AnimatorGraphOps) が持つ。別実装にすると、間隔がわずかに
    // 違うだけで整列し直すたび意味のない座標差分が混ざる。
    AutoLayoutAnimatorStates(ctx.graphLayouts[instanceId], animator);
    MarkDirty(ctx);
}

void AnimationGraphPanel::DeleteState(EditorContext& ctx,
                                      scene::AnimatorComponent& animator,
                                      int stateIndex,
                                      const std::string& instanceId)
{
    if (stateIndex < 0 || stateIndex >= static_cast<int>(animator.states.size())) {
        return;
    }
    const std::string removedName = animator.states[static_cast<size_t>(stateIndex)].name;
    animator.states.erase(animator.states.begin() + stateIndex);
    ctx.graphLayouts[instanceId].nodePositions.erase(removedName);
    ctx.graphLayouts[instanceId].blendTreeMotionPositions.erase(removedName);

    for (auto& state : animator.states) {
        state.transitions.erase(
            std::remove_if(state.transitions.begin(), state.transitions.end(),
                [&](const scene::AnimationTransition& transition) {
                    return transition.toStateName == removedName;
                }),
            state.transitions.end());
    }
    animator.anyStateTransitions.erase(
        std::remove_if(animator.anyStateTransitions.begin(),
                       animator.anyStateTransitions.end(),
            [&](const scene::AnimationTransition& transition) {
                return transition.toStateName == removedName;
            }),
        animator.anyStateTransitions.end());

    if (animator.defaultStateName == removedName) {
        animator.defaultStateName = animator.states.empty() ? std::string{} : animator.states.front().name;
    }
    if (animator.currentStateName == removedName) {
        animator.currentStateName.clear();
    }
    if (animator.blendToState == removedName) {
        animator.blendToState.clear();
    }
    m_selectedLink = {};
    m_selectedLinkKind = NodeKind::None;
    m_selectedLinkFromName.clear();
    MarkDirty(ctx);
}

void AnimationGraphPanel::RenameState(EditorContext& ctx,
                                      scene::AnimatorComponent& animator,
                                      int stateIndex,
                                      const std::string& oldName,
                                      const std::string& newName,
                                      const std::string& instanceId)
{
    if (!RenameStateInGraph(ctx, animator, stateIndex, oldName, newName, instanceId)) {
        return;
    }

    // 自分で起こした改名なので、パネル側の追従はここで済ませる。
    // 通知を残したままにすると次フレームに二重適用され (旧名はもう無いので実害は無いが)、
    // 「誰が改名したのか」が曖昧になるため、その場で消費しておく。
    AdoptStateRename(oldName, newName);
    ctx.requests.Cancel<request::AnimationGraphStateRenamed>();
}

void AnimationGraphPanel::RenameLayer(EditorContext& ctx,
                                      scene::AnimatorComponent& animator,
                                      const std::string& oldName,
                                      const std::string& newName)
{
    m_layerRenameError.clear();
    if (oldName.empty() || animator.FindLayer(oldName) == nullptr) {
        m_layerRenameError = LOCT("Layer not found.");
        return;
    }
    if (newName.empty()) {
        m_layerRenameError = LOCT("The Layer name cannot be empty.");
        return;
    }
    if (oldName == newName) {
        m_layerRenameActive = false;
        m_layerRenameFocusPending = false;
        return;
    }
    if (std::any_of(animator.layers.begin(), animator.layers.end(),
                    [&](const scene::AnimationLayer& layer) {
                        return layer.name == newName;
                    })) {
        m_layerRenameError = LOCT("A Layer with the same name already exists.");
        return;
    }

    animator.FindLayer(oldName)->name = newName;
    if (m_editingLayer == oldName) {
        m_editingLayer = newName;
    }
    RenameAnimationGraphSelectionLayer(ctx, oldName, newName);
    ctx.animationGraphLayerFocus = newName;
    m_layerRenameActive = false;
    m_layerRenameFocusPending = false;
    MarkDirty(ctx);
}

/// @note 名前が選択の権威なので、リネームしたら選択側も追従させる。忘れると次の
/// @note ResolveSelectionIndices で「消えたステート」と判定され、選択が外れる。
/// @note Inspector の Name 欄からの改名を取り込む入口も兼ねる。
void AnimationGraphPanel::AdoptStateRename(const std::string& oldName,
                                            const std::string& newName)
{
    if (oldName.empty() || newName.empty() || oldName == newName) {
        return;
    }

    for (std::string& selected : m_selectedStateNames)
        if (selected == oldName) {
            selected = newName;
        }
    if (m_openBlendTreeStateName == oldName) {
        m_openBlendTreeStateName = newName;
    }
    if (m_selectedLinkFromName == oldName) {
        m_selectedLinkFromName = newName;
    }
    if (m_pendingTransitionFromName == oldName) {
        m_pendingTransitionFromName = newName;
    }
    if (m_renamingStateName == oldName) {
        m_renamingStateName = newName;
    }
}

void AnimationGraphPanel::AdoptLayerRename(const std::string& oldName,
                                           const std::string& newName)
{
    if (oldName.empty() || newName.empty() || oldName == newName) {
        return;
    }
    if (m_editingLayer == oldName) {
        m_editingLayer = newName;
    }
    m_layerRenameActive = false;
    m_layerRenameFocusPending = false;
    m_layerRenameError.clear();
}

} // namespace fbzz::editor
