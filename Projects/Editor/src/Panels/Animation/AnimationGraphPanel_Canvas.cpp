/// @file    AnimationGraphPanel_Canvas.cpp
/// @brief   ステートマシンのノードキャンバス (ノード・リンク・コンテキストメニュー) の描画と見た目の部品。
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

constexpr float BASE_NODE_CARD_WIDTH = 188.0f;

ImVec4 StateModeTextColor(scene::AnimationStateMode mode)
{
    switch (mode) {
    case scene::AnimationStateMode::Clip:
        return ImVec4(0.52f, 0.72f, 1.00f, 1.0f);
    case scene::AnimationStateMode::BlendTree1D:
        return ImVec4(0.35f, 0.88f, 0.94f, 1.0f);
    case scene::AnimationStateMode::BlendTree2D:
        return ImVec4(0.78f, 0.58f, 1.00f, 1.0f);
    }
    return ImVec4(0.75f, 0.75f, 0.75f, 1.0f);
}

/// @note ステートノードの論理幅。ImNodes はノードの幅を「本体で一番広い項目」で決めるため、
/// @note クリップの絶対パスをそのまま流すとノード 1 個が画面幅を超える。ここを唯一の基準にし、
/// @note 収まらない文字列は省略してツールチップへ逃がす。
constexpr float STATE_NODE_WIDTH = 178.0f;

/// @note ノード本体の実効テキスト幅 (スクリーンピクセル)。CalcTextSize はズーム後の
/// @note ピクセルを返すので、論理幅にも同じズームを掛けて同じ空間で比較する。
float NodeTextBudget(float zoom)
{
    constexpr float PADDING = 18.0f;
    return (std::max)((STATE_NODE_WIDTH - PADDING) * (std::max)(zoom, 0.05f), 24.0f);
}

/// @note 収まらない分だけ末尾を省略する。ImGui::TextUnformatted と違い改行も折り返しもしない。
/// @note 折り返しにしない: ImNodes は折り返し幅を知らないため、TextWrapped でもノードは長い方の
/// @note       行幅まで広がる。省略しないと幅は縮まらない。
std::string ElideToWidth(const std::string& text, float budget)
{
    return widgets::ElideToWidth(text.c_str(), budget);
}

void TextElided(const std::string& text, float budget)
{
    ImGui::TextUnformatted(ElideToWidth(text, budget).c_str());
}

void TextElidedDisabled(const std::string& text, float budget)
{
    ImGui::TextDisabled("%s", ElideToWidth(text, budget).c_str());
}

/// @note 絶対パスからファイル名だけを残す。
/// @note `Library/Baked` 配下の `.anim` はハッシュディレクトリを挟むため (`.../<hash>/anims/Walk.anim`)、
/// @note       途中のハッシュは読み手に何も伝えない。全文はツールチップに残す。
std::string SourceFileName(const std::string& sourcePath)
{
    if (sourcePath.empty()) {
        return {};
    }
    const std::size_t slash = sourcePath.find_last_of("/\\");
    return slash == std::string::npos ? sourcePath : sourcePath.substr(slash + 1);
}

/// @note ノード本体から外した情報の置き場。ホバーしたときだけ全部出す。
std::string BuildStateTooltip(const scene::AnimationState& state)
{
    std::string tooltip = state.name.empty() ? "(Unnamed)" : state.name;
    tooltip += "\n";
    tooltip += scene::ANIMATION_STATE_MODE_TABLE.ToDisplayCString(state.mode, "UNKNOWN");

    switch (state.mode) {
    case scene::AnimationStateMode::Clip:
        tooltip += "\nClip: ";
        tooltip += state.clipName.empty() ? "(none)" : state.clipName;
        tooltip += "\nSource: ";
        tooltip += state.sourcePath.empty() ? "(none)" : state.sourcePath;
        break;
    case scene::AnimationStateMode::BlendTree1D:
        tooltip += "\nParam: ";
        tooltip += state.blendTree1D.paramName.empty() ? "<none>" : state.blendTree1D.paramName;
        tooltip += "\n" + std::to_string(state.blendTree1D.motions.size())
                 + " motions (double-click to open)";
        break;
    case scene::AnimationStateMode::BlendTree2D:
        tooltip += "\nParams: ";
        tooltip += (state.blendTree2D.paramX.empty() ? "<none>" : state.blendTree2D.paramX);
        tooltip += " / ";
        tooltip += (state.blendTree2D.paramY.empty() ? "<none>" : state.blendTree2D.paramY);
        tooltip += "\n" + std::to_string(state.blendTree2D.motions.size())
                 + " motions (double-click to open)";
        break;
    }

    char meta[96];
    std::snprintf(meta, sizeof(meta), "\n%s | Speed %.2f | IK %.2f | %d transition%s",
                  state.loop ? "LOOP" : "ONCE", state.speed, state.ikWeight,
                  static_cast<int>(state.transitions.size()),
                  state.transitions.size() == 1 ? "" : "s");
    tooltip += meta;
    return tooltip;
}

std::string BuildTransitionBadge(const scene::AnimationTransition& transition)
{
    std::string result;
    if (transition.hasExitTime) {
        char exitBuffer[32]{};
        std::snprintf(
            exitBuffer,
            sizeof(exitBuffer),
            LOCT("Exit %.0f%%"),
            transition.exitTime * 100.0f);
        result = exitBuffer;
    }

    if (!transition.conditions.empty()) {
        if (!result.empty()) {
            result += "  |  ";
        }
        const auto& condition = transition.conditions.front();
        result += condition.paramName;
        result += " ";
        result += scene::CONDITION_OP_TABLE.ToDisplayCString(condition.op, "?");
        if (IsFloatCondition(condition.op)) {
            char thresholdBuffer[32]{};
            std::snprintf(
                thresholdBuffer,
                sizeof(thresholdBuffer),
                " %.2f",
                condition.threshold);
            result += thresholdBuffer;
        }
        if (transition.conditions.size() > 1) {
            result += " +" + std::to_string(transition.conditions.size() - 1);
        }
    }

    return result.empty() ? "Immediate" : result;
}

unsigned int NodeBackgroundColor(scene::AnimationStateMode mode,
                                 bool isCurrent,
                                 bool isDefault)
{
    if (isCurrent) {
        return IM_COL32(24, 72, 48, 255);
    }
    if (isDefault) {
        return IM_COL32(74, 57, 22, 255);
    }
    if (mode == scene::AnimationStateMode::BlendTree1D) {
        return IM_COL32(27, 44, 52, 255);
    }
    if (mode == scene::AnimationStateMode::BlendTree2D) {
        return IM_COL32(42, 34, 54, 255);
    }
    return IM_COL32(34, 39, 47, 255);
}

unsigned int NodeTitleColor(scene::AnimationStateMode mode,
                            bool isCurrent,
                            bool isDefault)
{
    if (isCurrent) {
        return IM_COL32(41, 138, 82, 255);
    }
    if (isDefault) {
        return IM_COL32(156, 112, 32, 255);
    }
    if (mode == scene::AnimationStateMode::BlendTree1D) {
        return IM_COL32(35, 91, 105, 255);
    }
    if (mode == scene::AnimationStateMode::BlendTree2D) {
        return IM_COL32(91, 57, 112, 255);
    }
    return IM_COL32(54, 62, 72, 255);
}

unsigned int NodeOutlineColor(bool isCurrent, bool isDefault)
{
    if (isCurrent) {
        return IM_COL32(78, 226, 136, 255);
    }
    if (isDefault) {
        return IM_COL32(237, 184, 67, 255);
    }
    return IM_COL32(108, 118, 132, 255);
}

} // namespace

namespace animgraph {

bool IsFloatCondition(scene::ConditionOp op)
{
    return static_cast<int>(op) <= static_cast<int>(scene::ConditionOp::NotEqual);
}

} // namespace animgraph

void AnimationGraphPanel::DrawNodeCanvas(
    EditorContext& ctx,
    scene::AnimatorComponent& animator,
    const std::string& instanceId)
{
    ImGui::BeginChild("##AnimationGenericGraph", ImVec2(0.0f, 0.0f), true,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // 名前 (権威) から添字 (派生値) を作り直す。以降のコードは添字で書けるが、
    // その添字は常に「今の states[]」と一致していることがここで保証される。
    ResolveSelectionIndices(animator);

    // リネームのポップアップは、どのポップアップの内側でもないここで開く: MenuItem のハンドラから
    // OpenPopup すると親メニューの子として開かれ、親が閉じると同時に消える
    // (コンテキストメニューの Rename が動かなかった原因)。
    if (m_renameRequested) {
        m_renameRequested = false;
        m_renameError.clear();
        m_renameFocusPending = true;
        ImGui::OpenPopup("##AnimationGenericRename");
    }

    auto& layout = ctx.graphLayouts[instanceId];
    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        const auto& state = animator.states[static_cast<std::size_t>(i)];
        if (!layout.nodePositions.contains(state.name)) {
            layout.nodePositions[state.name] = { 80.0f + 260.0f * static_cast<float>(i), 80.0f };
        }
    }

    GraphView view;
    GraphNodeView entry;
    entry.id = EntryNodeId();
    entry.position = layout.entryPosition;
    entry.title = "Entry";
    entry.titleColor = IM_COL32(50, 145, 82, 255);
    entry.backgroundColor = IM_COL32(35, 82, 55, 255);
    entry.inputs = {};
    entry.outputs.push_back({ EntryOutputPinId(), "START", IM_COL32(92, 220, 132, 255),
                              IM_COL32(150, 255, 178, 255), GraphPinShape::TriangleFilled });
    entry.drawBody = [this, &animator]() {
        const char* target = "<none>";
        if (!animator.defaultStateName.empty()) {
            target = animator.defaultStateName.c_str();
        } else if (!animator.states.empty()) {
            target = animator.states.front().name.c_str();
        }
        ImGui::TextDisabled("%s", LOCT("DEFAULT FLOW"));
        ImGui::Text(LOCT("Target: %s"), target);
    };
    view.nodes.push_back(std::move(entry));

    GraphNodeView anyState;
    anyState.id = AnyStateNodeId();
    anyState.position = layout.anyStatePosition;
    anyState.title = "Any State";
    anyState.titleColor = IM_COL32(125, 65, 145, 255);
    anyState.backgroundColor = IM_COL32(75, 45, 85, 255);
    anyState.inputs = {};
    anyState.outputs.push_back({ AnyStateOutputPinId(), "OUT", IM_COL32(210, 118, 232, 255),
                                 IM_COL32(242, 176, 255, 255), GraphPinShape::TriangleFilled });
    anyState.drawBody = [&animator]() {
        ImGui::TextDisabled("%s", LOCT("GLOBAL TRANSITIONS"));
        ImGui::Text(LOCT("%d transition%s"), static_cast<int>(animator.anyStateTransitions.size()),
                     animator.anyStateTransitions.size() == 1 ? "" : "s");
    };
    view.nodes.push_back(std::move(anyState));

    // Slot 疑似ノード。Base Layer には Slot が無いので、レイヤーを見ているときだけ出す。
    // Slot はレイヤーへ «外から» 差し込まれる再生で遷移グラフには一切現れない。GreenWare の
    // 抜刀・斬撃・被弾リアクションは全部これで、置かないと空のキャンバスしか出ず「何がこの
    // レイヤーを鳴らしているのか」がエディターから見えなかった。
    if (scene::AnimationLayer* slotLayer = animator.FindLayer(m_editingLayer)) {
        GraphNodeView slot;
        slot.id = SlotNodeId();
        slot.position = layout.slotPosition;
        slot.title = "Slot";
        slot.titleColor = slotLayer->slot.active
            ? IM_COL32(50, 145, 82, 255) : IM_COL32(58, 96, 128, 255);
        slot.backgroundColor = IM_COL32(40, 58, 74, 255);
        slot.drawDefaultInputs = false;
        slot.drawDefaultOutputs = false;
        slot.minWidth = STATE_NODE_WIDTH;
        slot.tooltip =
            LOCT("Injected from script with PlaySlot(\"") + slotLayer->name + LOCT("\", ...) as a\n"
                                                           "one-shot playback. It overlays the state machine output.\n"
                                                           "A layer has only one Slot, so if several writers inject into\n"
                                                           "the same layer, the later one erases the earlier playback.");
        slot.drawBody = [this, slotLayer, &ctx]() {
            const float budget = NodeTextBudget(m_canvasZoom);
            const auto& slotState = slotLayer->slot;
            if (slotState.active) {
                TextElided(slotState.clipName.empty()
                    ? (slotState.sourcePath.empty()
                        ? std::string(LOCT("(no clip)")) : SourceFileName(slotState.sourcePath))
                    : slotState.clipName, budget);
                char meta[64];
                std::snprintf(meta, sizeof(meta), "slot %.0f%%  layer %.0f%%%s",
                              slotState.weight * 100.0f, slotLayer->weight * 100.0f,
                              slotState.stopping ? "  fading out" : "");
                TextElidedDisabled(meta, budget);
                ImGui::ProgressBar(std::clamp(slotState.weight, 0.0f, 1.0f), { -1.0f, 4.0f }, "");
            } else {
                TextElidedDisabled("idle", budget);
                // 停止中はフェード時間がこのノードの唯一の «設定» なので、その場で触らせる。
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::DragFloat("##slot_fade_in", &slotLayer->slot.fadeInDuration,
                                     0.005f, 0.0f, 2.0f, "in %.3fs")) {
                    MarkDirty(ctx);
                }
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::DragFloat("##slot_fade_out", &slotLayer->slot.fadeOutDuration,
                                     0.005f, 0.0f, 2.0f, "out %.3fs")) {
                    MarkDirty(ctx);
                }
            }
        };
        view.nodes.push_back(std::move(slot));
    }

    for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
        auto* state = &animator.states[static_cast<std::size_t>(i)];
        GraphNodeView node;
        node.id = NodeId(i);
        node.position = layout.nodePositions[state->name];
        node.title = state->name;
        // タイトル帯は静的な状態を表す面 (GraphView.hpp の色使い分け規約)。
        // 検索ヒットは「今これを探している」という一時的だが静的な状態なので、
        // 実行中 (緑) / 既定 (橙) より優先して染める。
        const bool searchHit =
            std::find(m_searchHits.begin(), m_searchHits.end(), state->name) != m_searchHits.end();
        node.titleColor = searchHit
            ? IM_COL32(28, 118, 168, 255)
            : (state->name == animator.currentStateName
                ? IM_COL32(50, 145, 82, 255)
                : (state->name == animator.defaultStateName
                    ? IM_COL32(154, 107, 40, 255) : IM_COL32(72, 82, 98, 255)));
        node.backgroundColor = IM_COL32(52, 58, 69, 255);
        node.outlineColor = i == m_selectedNode ? IM_COL32(255, 198, 92, 255) : 0;
        node.outlineThickness = i == m_selectedNode ? 2.5f : 0.0f;
        node.inputs.push_back({ InputPinId(i), "IN", IM_COL32(82, 164, 255, 255),
                                IM_COL32(132, 210, 255, 255), GraphPinShape::CircleFilled });
        node.outputs.push_back({ OutputPinId(i), "OUT", IM_COL32(255, 156, 72, 255),
                                 IM_COL32(255, 202, 118, 255), GraphPinShape::CircleFilled });
        node.minWidth = STATE_NODE_WIDTH;
        // 本文から外した情報 (絶対パス・全パラメーター) はここへ集約する。
        node.tooltip = BuildStateTooltip(*state);
        node.titleFontScale = 1.05f;
        node.drawTitle = [this, state, &animator]() {
            const bool current = state->name == animator.currentStateName;
            const bool isDefault = !current
                && (state->name == animator.defaultStateName
                    || (animator.defaultStateName.empty() && state == &animator.states.front()));
            // バッジのぶんだけ名前の取り分を削る。名前が長くてもノードは広がらない。
            const char* badge = current ? "  \xe2\x97\x8f" : (isDefault ? "  \xe2\x96\xb6" : "");
            const float budget = NodeTextBudget(m_canvasZoom)
                - (badge[0] != '\0' ? ImGui::CalcTextSize(badge).x : 0.0f);
            TextElided(state->name.empty() ? "(Unnamed)" : state->name, budget);
            if (current) {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::TextColored({ 0.45f, 1.0f, 0.62f, 1.0f }, "%s", badge);
            } else if (isDefault) {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::TextColored({ 1.0f, 0.76f, 0.28f, 1.0f }, "%s", badge);
            }
        };
        node.drawBody = [this, state, &animator]() {
            const float budget = NodeTextBudget(m_canvasZoom);
            switch (state->mode) {
            case scene::AnimationStateMode::Clip:
                // Clip Name 未設定でも Source だけは入っていることが多い (FBX に 1 テイク)。
                // "(no clip)" と出すと本当に未接続なのか区別できないので、実体名へ落とす。
                TextElided(!state->clipName.empty()
                    ? state->clipName
                    : (state->sourcePath.empty()
                        ? std::string(LOCT("(no clip)")) : SourceFileName(state->sourcePath)),
                    budget);
                break;
            case scene::AnimationStateMode::BlendTree1D:
                TextElided(state->blendTree1D.paramName.empty()
                    ? "Blend Tree 1D" : ("Blend Tree  " + state->blendTree1D.paramName), budget);
                break;
            case scene::AnimationStateMode::BlendTree2D:
                TextElided(state->blendTree2D.paramX.empty() && state->blendTree2D.paramY.empty()
                    ? "Blend Tree 2D"
                    : ("Blend Tree  " + state->blendTree2D.paramX + " / " + state->blendTree2D.paramY),
                    budget);
                break;
            }

            // 1 行に畳む。ノードで知りたいのは「ループするか」「等速か」「遷移が有るか」
            // の 3 つで、正確な数値は Inspector 側が持つ。
            std::string meta = state->loop ? "loop" : "once";
            if (std::abs(state->speed - 1.0f) > 0.001f) {
                char speedText[32];
                std::snprintf(speedText, sizeof(speedText), "  %.2gx", state->speed);
                meta += speedText;
            }
            const int transitionCount = static_cast<int>(state->transitions.size());
            if (transitionCount > 0) {
                char transitionText[32];
                std::snprintf(transitionText, sizeof(transitionText), "  \xe2\x86\x92%d", transitionCount);
                meta += transitionText;
            }
            TextElidedDisabled(meta, budget);

            if (state->name == animator.currentStateName) {
                ImGui::ProgressBar(animator.GetNormalizedTime(), { -1.0f, 4.0f }, "");
            }
        };
        view.nodes.push_back(std::move(node));
    }

    for (int from = 0; from < static_cast<int>(animator.states.size()); ++from) {
        const auto& state = animator.states[static_cast<std::size_t>(from)];
        for (int ti = 0; ti < static_cast<int>(state.transitions.size()); ++ti) {
            const auto& transition = state.transitions[static_cast<std::size_t>(ti)];
            const int to = FindStateIndexByName(animator, transition.toStateName);
            if (to < 0) {
                continue;
            }
            GraphLinkView link;
            link.id = LinkId(from, ti);
            link.fromPin = OutputPinId(from);
            link.toPin = InputPinId(to);
            link.color = transition.hasExitTime ? IM_COL32(228, 169, 73, 225) : IM_COL32(96, 164, 224, 220);
            link.hoveredColor = IM_COL32(140, 213, 255, 255);
            link.selectedColor = IM_COL32(255, 224, 125, 255);
            link.arrowSize = 7.0f;
            view.links.push_back(link);
        }
    }
    for (int ti = 0; ti < static_cast<int>(animator.anyStateTransitions.size()); ++ti) {
        const int to = FindStateIndexByName(animator, animator.anyStateTransitions[static_cast<std::size_t>(ti)].toStateName);
        if (to < 0) {
            continue;
        }
        GraphLinkView link;
        link.id = AnyStateLinkId(ti);
        link.fromPin = AnyStateOutputPinId();
        link.toPin = InputPinId(to);
        link.color = IM_COL32(177, 96, 214, 225);
        link.hoveredColor = IM_COL32(222, 144, 255, 255);
        link.selectedColor = IM_COL32(255, 224, 125, 255);
        link.pattern = GraphLinkPattern::Dashed;
        link.arrowSize = 7.0f;
        view.links.push_back(link);
    }
    // 再生中の遷移を線の上で進める。数字だけではツールバーの "-> KatanaDraw 43%" とどの線が
    // 対応するか分からず、Any State は線が何本も出るので特に読めなかった。
    // 同じ遷移先へ «そのステートからの遷移» と «Any State からの遷移» が両方ある場合、どちらが
    // 発火したかはランタイムが残していないため、ステート自身の遷移を優先する。
    if (!animator.blendToState.empty() && animator.blendWeight > 0.0f) {
        const float progress = std::clamp(animator.blendWeight, 0.0f, 1.0f);
        const int from = FindStateIndexByName(animator, animator.currentStateName);
        int activeLinkId = 0;
        if (from >= 0) {
            const auto& transitions = animator.states[static_cast<std::size_t>(from)].transitions;
            for (int ti = 0; ti < static_cast<int>(transitions.size()); ++ti) {
                if (transitions[static_cast<std::size_t>(ti)].toStateName == animator.blendToState) {
                    activeLinkId = LinkId(from, ti);
                    break;
                }
            }
        }
        if (activeLinkId == 0) {
            for (int ti = 0; ti < static_cast<int>(animator.anyStateTransitions.size()); ++ti) {
                if (animator.anyStateTransitions[static_cast<std::size_t>(ti)].toStateName
                        == animator.blendToState) {
                    activeLinkId = AnyStateLinkId(ti);
                    break;
                }
            }
        }
        for (auto& link : view.links) {
            if (link.id != activeLinkId) {
                continue;
            }
            link.progress = progress;
            link.progressColor = IM_COL32(126, 245, 168, 255);
            link.thickness = 4.0f;
            break;
        }
    }

    int entryTarget = FindStateIndexByName(animator, animator.defaultStateName);
    if (entryTarget < 0 && !animator.states.empty()) {
        entryTarget = 0;
    }
    if (entryTarget >= 0) {
        GraphLinkView link;
        link.id = EntryLinkId();
        link.fromPin = EntryOutputPinId();
        link.toPin = InputPinId(entryTarget);
        link.color = IM_COL32(80, 210, 128, 230);
        link.hoveredColor = IM_COL32(128, 244, 166, 255);
        link.selectedColor = IM_COL32(255, 198, 92, 255);
        link.arrowSize = 7.0f;
        view.links.push_back(link);
    }

    m_graphCanvas.SetZoom(m_canvasZoom);
    GraphCanvas::Config config;
    config.id = "##AnimationGenericGraphCanvas";
    config.showMiniMap = true;
    config.showGrid = true;
    config.editable = CanEditAnimationGraph(ctx);
    const GraphInteraction interaction = m_graphCanvas.Draw(view, config);
    m_canvasZoom = m_graphCanvas.Zoom();

    if (interaction.selectionChanged) {
        CaptureCanvasSelection(animator, interaction.selectedNodes, interaction.selectedLinks);
        ResolveSelectionIndices(animator);
        m_selectionOwnerInstanceId = instanceId;
    }
    // リネームを開始する共通経路。実際に開くのは次フレームの先頭 (m_renameRequested)。
    const auto beginRename = [this, &animator](int stateIndex) {
        if (stateIndex < 0 || stateIndex >= static_cast<int>(animator.states.size())) {
            return;
        }
        m_renamingStateName = animator.states[static_cast<std::size_t>(stateIndex)].name;
        std::snprintf(m_renameBuffer, sizeof(m_renameBuffer), "%s",
                      m_renamingStateName.c_str());
        m_renameRequested = true;
    };

    // ダブルクリック =「中へ入る」に統一し、リネームは F2 と右クリックに寄せる。
    // Blend Tree を持たないステートでは何も起きないのが正しい。
    if (interaction.nodeDoubleClicked) {
        for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
            if (NodeId(i) != interaction.doubleClickedNode) {
                continue;
            }
            const auto mode = animator.states[static_cast<std::size_t>(i)].mode;
            if (mode == scene::AnimationStateMode::BlendTree1D
                || mode == scene::AnimationStateMode::BlendTree2D) {
                m_openBlendTreeStateName = animator.states[static_cast<std::size_t>(i)].name;
                m_openBlendTreeState = i;
                m_selectedMotion = -1;
                m_graphCanvas.ClearSelection();
            }
            break;
        }
    }
    if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
        && !ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F2)) {
        beginRename(m_selectedNode);
    }

    bool moved = false;
    for (const auto& move : interaction.movedNodes) {
        if (move.nodeId == EntryNodeId()) {
            layout.entryPosition = move.position;
        } else if (move.nodeId == AnyStateNodeId()) {
            layout.anyStatePosition = move.position;
        } else if (move.nodeId == SlotNodeId()) {
            layout.slotPosition = move.position;
        } else {
            for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
                if (NodeId(i) == move.nodeId) {
                    layout.nodePositions[animator.states[static_cast<std::size_t>(i)].name] = move.position;
                    moved = true;
                    break;
                }
            }
        }
        moved = true;
    }
    if (moved) {
        MarkDirty(ctx);
    }

    auto stateIndexFromInput = [&](int pin) {
        for (int i = 0; i < static_cast<int>(animator.states.size()); ++i)
            if (InputPinId(i) == pin) {
                return i;
            }
        return -1;
    };
    auto sourceFromOutput = [&](int pin) {
        if (pin == EntryOutputPinId()) {
            return -3;
        }
        if (pin == AnyStateOutputPinId()) {
            return -2;
        }
        for (int i = 0; i < static_cast<int>(animator.states.size()); ++i)
            if (OutputPinId(i) == pin) {
                return i;
            }
        return -1;
    };
    if (interaction.linkCreated) {
        const int source = sourceFromOutput(interaction.createdFromPin);
        const int target = stateIndexFromInput(interaction.createdToPin);
        if (source == -3 && target >= 0) {
            animator.defaultStateName = animator.states[static_cast<std::size_t>(target)].name;
            MarkDirty(ctx);
        } else if (source == -2 && target >= 0) {
            const auto& targetName = animator.states[static_cast<std::size_t>(target)].name;
            const bool exists = std::any_of(animator.anyStateTransitions.begin(), animator.anyStateTransitions.end(),
                [&targetName](const scene::AnimationTransition& t) { return t.toStateName == targetName; });
            if (!exists) {
                animator.anyStateTransitions.push_back({});
                animator.anyStateTransitions.back().toStateName = targetName;
                m_selectedLink = { -2, static_cast<int>(animator.anyStateTransitions.size()) - 1 };
                m_selectedLinkKind = NodeKind::AnyState;
                m_selectedLinkFromName.clear();
                MarkDirty(ctx);
            }
        } else if (source >= 0 && target >= 0) {
            AddTransition(ctx, animator, source, target);
        }
    }
    for (const int linkId : interaction.destroyedLinks) {
        const LinkRef link = ResolveLink(linkId, animator);
        if (link.fromStateIndex == -2 && link.transitionIndex >= 0) {
            animator.anyStateTransitions.erase(animator.anyStateTransitions.begin() + link.transitionIndex);
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
            m_selectedLinkFromName.clear();
            MarkDirty(ctx);
        } else if (link.fromStateIndex >= 0 && link.transitionIndex >= 0) {
            auto& transitions = animator.states[static_cast<std::size_t>(link.fromStateIndex)].transitions;
            transitions.erase(transitions.begin() + link.transitionIndex);
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
            m_selectedLinkFromName.clear();
            MarkDirty(ctx);
        }
    }
    // 選択中のステートを「すべて」消す。DeleteState は erase で添字を詰めるので、
    // 添字のリストを順に渡すと 2 件目以降が別のステートを指す。名前で引き直す。
    const auto deleteSelectedStates = [&]() {
        if (m_selectedStateNames.empty()) {
            return;
        }
        const std::vector<std::string> targets = m_selectedStateNames;
        for (const std::string& name : targets) {
            const int index = IndexOfState(animator, name);
            if (index >= 0) {
                DeleteState(ctx, animator, index, instanceId);
            }
        }
        ClearSelectionState();
        m_graphCanvas.ClearSelection();
    };

    if (interaction.deleteRequested) {
        if (!m_selectedStateNames.empty()) {
            deleteSelectedStates();
        } else if (m_selectedLink.fromStateIndex == -2 && m_selectedLink.transitionIndex >= 0) {
            animator.anyStateTransitions.erase(animator.anyStateTransitions.begin() + m_selectedLink.transitionIndex);
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
            m_selectedLinkFromName.clear();
            MarkDirty(ctx);
        } else if (m_selectedLink.fromStateIndex >= 0 && m_selectedLink.transitionIndex >= 0) {
            auto& transitions = animator.states[static_cast<std::size_t>(m_selectedLink.fromStateIndex)].transitions;
            transitions.erase(transitions.begin() + m_selectedLink.transitionIndex);
            m_selectedLink = {};
            m_selectedLinkKind = NodeKind::None;
            m_selectedLinkFromName.clear();
            MarkDirty(ctx);
        }
    }
    if (interaction.duplicateRequested && m_selectedNode >= 0) {
        DuplicateState(ctx, animator, m_selectedNode, instanceId);
    }

    // Asset Browser からクリップを落として State を作る。
    if (interaction.assetDropped) {
        const std::string dropped = NormalizeAssetPath(interaction.droppedAssetPath);
        if (IsAnimationSourceAsset(dropped)) {
            AddStateAt(ctx, animator, StateNameFromAssetPath(dropped).c_str(),
                       instanceId, interaction.dropPosition.x, interaction.dropPosition.y);
            auto& created = animator.states.back();
            created.mode       = scene::AnimationStateMode::Clip;
            created.sourcePath = dropped;
            // AddStateAt は「既存クリップの先頭」を初期値に入れる。落としたアセットとは
            // 無関係な名前なので必ず捨て、Source 側の解決 (<Auto / First Clip>) に任せる。
            created.clipName.clear();
            created.clipIndex = -1;
            // Loop Time はクリップに焼かれた値を State の初期値として引き継ぐ
            // (Clip コンボで選び直したときと同じ規則)。
            EnsureSourceClipsLoaded(animator, dropped);
            if (const asset::AnimationClip* clip =
                    FindClip(animator, dropped, created.clipName, created.clipIndex)) {
                created.loop = clip->loop;
            }
            MarkDirty(ctx);
        }
    }

    if (interaction.contextMenuRequested) {
        m_contextSpawnX = interaction.contextSpawnPosition.x;
        m_contextSpawnY = interaction.contextSpawnPosition.y;
        ImGui::OpenPopup("##AnimationGenericCanvasMenu");
    }
    if (interaction.nodeContextMenuRequested) {
        // ノードは種別で判定し、ステートは NodeId() の逆引きで特定する。
        // ID 体系へ直接依存すると Entry のような特殊 ID がどの分岐にも入らない。
        const int contextNode = interaction.contextMenuNode;
        if (contextNode == AnyStateNodeId()) {
            ClearSelectionState();
            m_selectedKind = NodeKind::AnyState;
            m_selectedAnyState = true;
        } else if (contextNode == EntryNodeId()) {
            ClearSelectionState();
            m_selectedKind = NodeKind::Entry;
        } else if (contextNode == SlotNodeId()) {
            ClearSelectionState();
            m_selectedKind = NodeKind::Slot;
        } else {
            for (int i = 0; i < static_cast<int>(animator.states.size()); ++i) {
                if (NodeId(i) != contextNode) {
                    continue;
                }
                // 右クリックしたノードが選択外なら、そのノードだけを選び直す。
                // 選択済みなら複数選択を保つ (まとめて Delete したい流れを壊さない)。
                const std::string& name = animator.states[static_cast<std::size_t>(i)].name;
                const bool alreadySelected =
                    std::find(m_selectedStateNames.begin(), m_selectedStateNames.end(), name)
                        != m_selectedStateNames.end();
                if (!alreadySelected) {
                    SelectStateByName(animator, name);
                } else {
                    m_selectedNode = i;
                }
                break;
            }
        }
        ImGui::OpenPopup("##AnimationGenericNodeMenu");
    }
    if (ImGui::BeginPopup("##AnimationGenericCanvasMenu")) {
        if (ImGui::MenuItem(LOC("+ Empty Node"))) {
            AddStateAt(ctx, animator, "NewNode", instanceId, m_contextSpawnX, m_contextSpawnY);
        }
        if (ImGui::MenuItem(LOC("Auto Layout"))) {
            AutoLayoutStates(ctx, animator, instanceId);
        }
        if (ImGui::MenuItem(LOC("Center View"))) {
            m_graphCanvas.ResetView();
        }
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##AnimationGenericNodeMenu")) {
        if (m_selectedNode >= 0 && m_selectedNode < static_cast<int>(animator.states.size())) {
            auto& state = animator.states[static_cast<std::size_t>(m_selectedNode)];
            if (ImGui::MenuItem(LOC("Set as Default"))) {
                animator.defaultStateName = state.name;
                MarkDirty(ctx);
            }
            if ((state.mode == scene::AnimationStateMode::BlendTree1D || state.mode == scene::AnimationStateMode::BlendTree2D)
                && ImGui::MenuItem(LOC("Open Blend Tree"))) {
                m_openBlendTreeStateName = state.name;
                m_openBlendTreeState = m_selectedNode;
                m_selectedMotion = -1;
                m_graphCanvas.ClearSelection();
            }
            if (ImGui::MenuItem(LOC("Duplicate"))) {
                DuplicateState(ctx, animator, m_selectedNode, instanceId);
            }
            if (ImGui::MenuItem(LOC("Delete"))) {
                deleteSelectedStates();
            }
            // OpenPopup はここで呼ばない (親メニューの子として開かれ、すぐ閉じてしまう)。
            // 次フレームの先頭で開く。
            if (ImGui::MenuItem(LOC("Rename"), "F2")) {
                beginRename(m_selectedNode);
            }
        } else if (m_selectedAnyState) {
            ImGui::TextDisabled("%s", LOCT("Any State"));
        } else if (m_selectedKind == NodeKind::Slot) {
            // Slot は定義がスクリプト側にあるので、ここから作れるものが無い。
            // 何も出さないと «メニューが壊れている» ように見えるため、理由を書く。
            ImGui::TextDisabled("%s", LOCT("Slot"));
            ImGui::Separator();
            ImGui::TextDisabled("%s", LOCT("Driven by script (PlaySlot / StopSlot)"));
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopup("##AnimationGenericRename")) {
        // 開いた最初のフレームだけ入力欄へフォーカスを移す: 無いと F2 や右クリックで開いても
        // 欄をクリックするまで打てず、「リネームできない」という体験になっていた。
        if (m_renameFocusPending) {
            ImGui::SetKeyboardFocusHere();
            m_renameFocusPending = false;
        }
        const bool committed = ImGui::InputText(
            LOC("Name"), m_renameBuffer, sizeof(m_renameBuffer),
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

        if (!m_renameError.empty()) {
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", m_renameError.c_str());
        }

        // Enter で確定。閉じるのは成功したときだけで、弾かれたら理由を出したまま残す: 以前は
        // 無言で失敗して閉じていたため、「打って Enter したのに名前が変わらない」理由が出なかった。
        if (committed && m_renamingNode >= 0) {
            const std::string oldName =
                animator.states[static_cast<std::size_t>(m_renamingNode)].name;
            const std::string newName = m_renameBuffer;
            if (newName.empty()) {
                m_renameError = LOCT("Name cannot be empty.");
            } else if (newName != oldName && IndexOfState(animator, newName) >= 0) {
                m_renameError = LOCT("A state with this name already exists: ") + newName;
            } else {
                RenameState(ctx, animator, m_renamingNode, oldName, newName, instanceId);
                m_renamingStateName.clear();
                m_renameError.clear();
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::TextDisabled("%s", LOCT("Enter to apply / Esc to cancel"));
        ImGui::EndPopup();
    } else if (!m_renamingStateName.empty() && !m_renameRequested) {
        // ポップアップ外クリックや Esc で閉じられた。状態を残すと次回の F2 が
        // 「開いているつもり」で始まってしまうため、必ず片付ける。
        m_renamingStateName.clear();
        m_renameError.clear();
    }
    ImGui::EndChild();
}

} // namespace fbzz::editor
