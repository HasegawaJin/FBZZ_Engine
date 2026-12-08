/// @file    AnimationGraphPanel_Selection.cpp
/// @brief   Animation Graph の選択状態・ImNodes ID の割り当て・リンク解決。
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

/// @name 選択の同一性 (名前が権威 / 添字は派生値)
int AnimationGraphPanel::IndexOfState(const scene::AnimatorComponent& animator,
                                      const std::string& name)
{
    if (name.empty()) {
        return -1;
    }
    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i)
        if (animator.states[static_cast<std::size_t>(i)].name == name) {
            return i;
        }
    return -1;
}

void AnimationGraphPanel::ClearSelectionState()
{
    m_selectedStateNames.clear();
    m_selectedKind = NodeKind::None;
    m_selectedNode = -1;
    m_selectedAnyState = false;
    m_selectedLink = {};
    m_selectedLinkKind = NodeKind::None;
    m_selectedLinkFromName.clear();
}

/// @note 名前から添字を作り直す。states[] を触った直後と、描画の先頭で必ず通る。
/// @note 個別に添字を直して回ると、漏れた 1 箇所が「選択が別のステートを指す」不具合になる。
void AnimationGraphPanel::ResolveSelectionIndices(const scene::AnimatorComponent& animator)
{
    // 存在しなくなった名前を落とす (削除されたステートの選択はここで消える)。
    std::erase_if(m_selectedStateNames, [&](const std::string& name) {
        return IndexOfState(animator, name) < 0;
    });
    if (m_selectedStateNames.empty() && m_selectedKind == NodeKind::State) {
        m_selectedKind = NodeKind::None;
    }

    m_selectedNode = (m_selectedKind == NodeKind::State && !m_selectedStateNames.empty())
        ? IndexOfState(animator, m_selectedStateNames.front())
        : -1;
    m_selectedAnyState = (m_selectedKind == NodeKind::AnyState);

    // 遷移の選択。起点ステートが消えていたら選択ごと落とす。
    switch (m_selectedLinkKind) {
    case NodeKind::AnyState:
        m_selectedLink.fromStateIndex = -2;
        break;
    case NodeKind::State: {
        const int from = IndexOfState(animator, m_selectedLinkFromName);
        if (from < 0) {
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
        } else {
            m_selectedLink.fromStateIndex = from;
        }
        break;
    }
    default:
        m_selectedLink = {};
        m_selectedLinkKind = NodeKind::None;
        m_selectedLinkFromName.clear();
        break;
    }

    m_openBlendTreeState = IndexOfState(animator, m_openBlendTreeStateName);
    if (m_openBlendTreeState < 0) {
        m_openBlendTreeStateName.clear();
    }

    m_renamingNode = IndexOfState(animator, m_renamingStateName);

    switch (m_pendingTransitionKind) {
    case NodeKind::Entry:
        m_pendingTransitionFrom = -3;
        break;
    case NodeKind::AnyState:
        m_pendingTransitionFrom = -2;
        break;
    case NodeKind::State: {
        const int from = IndexOfState(animator, m_pendingTransitionFromName);
        m_pendingTransitionFrom = from;
        if (from < 0) {
            m_pendingTransitionKind = NodeKind::None;
        }
        break;
    }
    default:
        m_pendingTransitionFrom = -1;
        break;
    }
}

void AnimationGraphPanel::CaptureCanvasSelection(const scene::AnimatorComponent& animator,
                                                 const std::vector<int>& selectedNodes,
                                                 const std::vector<int>& selectedLinks)
{
    ClearSelectionState();

    if (!selectedLinks.empty()) {
        const LinkRef link = ResolveLink(selectedLinks.front(), animator);
        m_selectedLink = link;
        if (link.fromStateIndex == -2) {
            m_selectedLinkKind = NodeKind::AnyState;
        } else if (link.fromStateIndex >= 0 &&
                   link.fromStateIndex < static_cast<int>(animator.states.size())) {
            m_selectedLinkKind = NodeKind::State;
            m_selectedLinkFromName =
                animator.states[static_cast<std::size_t>(link.fromStateIndex)].name;
        }
        return;
    }

    // front() だけでなく全部を取る: 矩形選択で複数掴んでも 1 個しか覚えていなかったため、
    // 「見えている選択」と Delete が消す対象が食い違っていた。
    for (const int nodeId : selectedNodes) {
        if (nodeId == AnyStateNodeId()) {
            if (m_selectedKind == NodeKind::None) {
                m_selectedKind = NodeKind::AnyState;
            }
            continue;
        }
        if (nodeId == EntryNodeId()) {
            if (m_selectedKind == NodeKind::None) {
                m_selectedKind = NodeKind::Entry;
            }
            continue;
        }
        // Slot はステートではないので、選択しても Inspector の編集対象にはならない。
        // 種別だけ覚えて、Delete や Make Transition の対象から外す。
        if (nodeId == SlotNodeId()) {
            if (m_selectedKind == NodeKind::None) {
                m_selectedKind = NodeKind::Slot;
            }
            continue;
        }
        for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
            if (NodeId(i) != nodeId) {
                continue;
            }
            // ステートが 1 つでもあればステート選択とみなす
            m_selectedKind = NodeKind::State;
            m_selectedStateNames.push_back(animator.states[static_cast<std::size_t>(i)].name);
            break;
        }
    }
}

void AnimationGraphPanel::SelectStateByName(const scene::AnimatorComponent& animator,
                                            const std::string& name)
{
    ClearSelectionState();
    const int index = IndexOfState(animator, name);
    if (index < 0) {
        return;
    }

    m_selectedKind = NodeKind::State;
    m_selectedStateNames.push_back(name);
    m_selectedNode = index;
    // キャンバスへも伝える。パネル側だけだと、追加直後に Inspector には出るのに
    // グラフ上はどこも光っていない状態になる (VFX エディタと同じ規約)。
    m_graphCanvas.RequestSelection({ NodeId(index) });
}

int AnimationGraphPanel::NodeId(int stateIndex)
{
    return stateIndex + 1;
}

int AnimationGraphPanel::InputPinId(int stateIndex)
{
    return stateIndex * 2 + 1;
}

int AnimationGraphPanel::OutputPinId(int stateIndex)
{
    return stateIndex * 2 + 2;
}

int AnimationGraphPanel::LinkId(int fromStateIndex, int transitionIndex)
{
    return (fromStateIndex << 16) | transitionIndex;
}

int AnimationGraphPanel::AnyStateNodeId()
{
    return 1000000;
}

int AnimationGraphPanel::AnyStateOutputPinId()
{
    return 1000002;
}

int AnimationGraphPanel::AnyStateLinkId(int transitionIndex)
{
    return 0x70000000 | transitionIndex;
}

int AnimationGraphPanel::EntryNodeId()
{
    return 1000010;
}

int AnimationGraphPanel::EntryOutputPinId()
{
    return 1000012;
}

int AnimationGraphPanel::EntryLinkId()
{
    return 0x60000000;
}

int AnimationGraphPanel::SlotNodeId()
{
    return 1000020;
}

void AnimationGraphPanel::ClearInvalidSelection(const scene::AnimatorComponent& animator)
{
    if (m_selectedLink.fromStateIndex == -2) {
        if (m_selectedLink.transitionIndex < 0 ||
            m_selectedLink.transitionIndex >=
                static_cast<int>(animator.anyStateTransitions.size())) {
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
            m_selectedLinkFromName.clear();
        }
        return;
    }
    if (m_selectedLink.fromStateIndex < 0) {
        return;
    }
    if (m_selectedLink.fromStateIndex >= static_cast<int>(animator.states.size())) {
        m_selectedLink = {};
        m_selectedLinkKind = NodeKind::None;
        m_selectedLinkFromName.clear();
        return;
    }
    const auto& transitions = animator.states[static_cast<size_t>(m_selectedLink.fromStateIndex)].transitions;
    if (m_selectedLink.transitionIndex < 0 ||
        m_selectedLink.transitionIndex >= static_cast<int>(transitions.size())) {
        m_selectedLink = {};
        m_selectedLinkKind = NodeKind::None;
        m_selectedLinkFromName.clear();
    }
}

AnimationGraphPanel::LinkRef AnimationGraphPanel::ResolveLink(int linkId,
                                                              const scene::AnimatorComponent& animator) const
{
    if (linkId == EntryLinkId()) {
        return { -3, 0 };
    }
    if ((linkId & 0x70000000) == 0x70000000) {
        const int transitionIndex = linkId & 0x0fffffff;
        if (transitionIndex >= 0 &&
            transitionIndex < static_cast<int>(animator.anyStateTransitions.size())) {
            return { -2, transitionIndex };
        }
        return {};
    }
    const int from = linkId >> 16;
    const int transitionIndex = linkId & 0xffff;
    if (from < 0 || from >= static_cast<int>(animator.states.size())) {
        return {};
    }

    const auto& transitions = animator.states[static_cast<size_t>(from)].transitions;
    if (transitionIndex < 0 || transitionIndex >= static_cast<int>(transitions.size())) {
        return {};
    }
    return { from, transitionIndex };
}

} // namespace fbzz::editor
