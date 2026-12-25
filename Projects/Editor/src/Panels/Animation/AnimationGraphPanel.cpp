/// @file    AnimationGraphPanel.cpp
/// @brief   AnimatorComponent のステートマシンを編集するパネルの入口 (ライフサイクル・Controller 文書・シーン上の Animator の描画)。
/// @author  Hasegawa Jin
/// @date    2026-12-08
/// @note imnodes で State ノードと Transition リンクを描画し、AnimatorComponent を直接更新する。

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

/// @note このパネルが Inspector の表示対象を主張してよいか (パネルのウィンドウ内で呼ぶこと)。
/// @note 描くたびに公開すると、Viewport や Hierarchy で選び直しても次のフレームで
/// @note グラフの選択に上書きされる。「最後に触った面が勝つ」に揃える。
bool CanPublishSelection()
{
    return ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
}

GraphLayout ToEditorGraphLayout(const asset::AnimatorGraphLayout& source)
{
    GraphLayout layout;
    layout.entryPosition = ImVec2(source.entryPosition.x, source.entryPosition.y);
    layout.anyStatePosition = ImVec2(source.anyStatePosition.x, source.anyStatePosition.y);
    layout.slotPosition = ImVec2(source.slotPosition.x, source.slotPosition.y);
    for (const auto& [stateName, pos] : source.nodePositions) {
        layout.nodePositions[stateName] = ImVec2(pos.x, pos.y);
    }
    for (const auto& [stateName, positions] : source.blendTreeMotionPositions) {
        auto& dst = layout.blendTreeMotionPositions[stateName];
        dst.reserve(positions.size());
        for (const auto& pos : positions) {
            dst.emplace_back(pos.x, pos.y);
        }
    }
    return layout;
}

} // namespace

/// @note ImNodes のコンテキストは GraphCanvas が所有する。以前は旧描画経路のために
/// @note パネル側でも 1 つ作っており、パン・ズーム・選択が二重に存在していた。
void AnimationGraphPanel::OnInit(EditorContext&)
{
    m_graphCanvas.CreateContexts();
}

void AnimationGraphPanel::OnRegisterOperators(OperatorRegistry& registry)
{
    m_graphCanvas.RegisterViewOperators(registry, "animation.graph.view", &m_canvasZoom);
}

void AnimationGraphPanel::OnShutdown()
{
    m_graphCanvas.DestroyContexts();
}

void AnimationGraphPanel::OnRenderContent(EditorContext& ctx)
{
    FBZZ_PROFILE_SCOPE("AnimationGraphPanel::Render");

    // Inspector の改名を取り込んでから描画先を選ぶ。選択の添字は描画先のデータから引き直す。
    ApplyInspectorRenames(ctx);
    // Play 中は実行時状態が毎フレーム変わるため、監視表示で編集用スナップショットを作らない。
    const bool allowEditing = CanEditAnimationGraph(ctx);
    UpdateControllerPath(ctx);

    const std::string docPath = ctx.animationControllerEditorPath;
    if (asset::ClassifyAssetPath(docPath) == asset::AssetKind::AnimatorController) {
        DrawControllerDocument(ctx, docPath, allowEditing);
        return;
    }
    DrawSceneAnimator(ctx, allowEditing);
}

void AnimationGraphPanel::ApplyInspectorRenames(EditorContext& ctx)
{
    // Inspector の Name 欄で起きた改名を、パネルが名前で覚えている選択へ取り込む。
    // グラフデータ側 (遷移・レイアウト) の張り替えは RenameStateInGraph が済ませている。
    if (const auto stateRenamed = ctx.requests.Take<request::AnimationGraphStateRenamed>();
        stateRenamed && !stateRenamed->from.empty()) {
        AdoptStateRename(stateRenamed->from, stateRenamed->to);
    }
    if (const auto layerRenamed = ctx.requests.Take<request::AnimationGraphLayerRenamed>();
        layerRenamed && !layerRenamed->from.empty()) {
        const std::string oldName = layerRenamed->from;
        const std::string newName = layerRenamed->to;
        AdoptLayerRename(oldName, newName);
        RenameAnimationGraphSelectionLayer(ctx, oldName, newName);
    }
}

void AnimationGraphPanel::UpdateControllerPath(EditorContext& ctx)
{
    // 明示的に開いた文書は選択が動いても保持する。選択中のアセットを拾うのは未オープン時だけ。
    if (!m_requestedPath.empty()) {
        // 呼び出し元によって相対パスと絶対パスが混ざる。AssetDirtyRegistry のキーは
        // 絶対パス前提なので、ここで 1 度だけ揃える。
        const std::string requested =
            asset::AssetManager::ResolveAssetPath(m_requestedPath);
        m_requestedPath.clear();
        if (requested != ctx.animationControllerEditorPath) {
            ctx.animationControllerEditorPath = requested;
            // 下のロード経路へ落とす
            ctx.animationControllerEditor.reset();
        }
    } else if (ctx.animationControllerEditorPath.empty() &&
               asset::ClassifyAssetPath(ctx.selectedAssetPath) == asset::AssetKind::AnimatorController) {
        ctx.animationControllerEditorPath = ctx.selectedAssetPath;
    }
}

bool AnimationGraphPanel::LoadControllerDocument(EditorContext& ctx, const std::string& docPath)
{
    if (ctx.animationControllerEditor) {
        return true;
    }

    asset::AnimatorControllerAsset controller;
    if (!asset::LoadAnimatorControllerAsset(docPath, controller)) {
        ImGui::TextDisabled("%s", LOCT("Failed to load Animator Controller."));
        ImGui::TextDisabled("%s", docPath.c_str());
        if (ImGui::Button(LOC("Close"))) {
            ctx.animationControllerEditorPath.clear();
            ctx.animationControllerDirty = false;
        }
        return false;
    }
    ctx.animationControllerEditor = std::make_shared<scene::AnimatorComponent>();
    scene::ApplyAnimatorControllerAsset(
        controller, *ctx.animationControllerEditor);
    ctx.animationControllerDirty = false;
    ctx.graphLayouts[docPath] =
        ToEditorGraphLayout(controller.editorLayout);
    m_selectionOwnerInstanceId.clear();
    // 選択は名前から毎回復元されるため、文書を切り替えたら名前も消す。
    ClearSelectionState();
    m_openBlendTreeStateName.clear();
    m_openBlendTreeState = -1;
    m_selectedMotion = -1;
    m_pendingTransitionKind = NodeKind::None;
    m_pendingTransitionFromName.clear();
    m_pendingTransitionFrom = -1;
    m_renamingStateName.clear();
    m_renameRequested = false;
    m_renameError.clear();
    m_editingLayer.clear();
    m_graphCanvas.ClearSelection();
    m_graphCanvas.ResetView();
    ClearAnimationGraphSelection(ctx);
    return true;
}

void AnimationGraphPanel::DrawControllerDocument(
    EditorContext& ctx, const std::string& docPath, bool allowEditing)
{
    if (!LoadControllerDocument(ctx, docPath)) {
        return;
    }

    // Undo 用の正規形を保存 → 選択レイヤーで描画 → Inspector へ公開 → 正規形に戻して差分を記録。
    // Close が編集先を外したフレームも、レイヤーの復元と Undo の判定までは文書を生かす。
    const auto documentOwner = ctx.animationControllerEditor;
    auto& animator = *documentOwner;
    scene::AnimatorComponent undoBeforeAnimator;
    GraphLayout undoBeforeLayout;
    if (allowEditing) {
        // Base と各 Layer をまとめて Undo できるよう、差し替え前に保存する。
        undoBeforeAnimator = MakeAnimationGraphSnapshot(animator);
        undoBeforeLayout = ctx.graphLayouts[docPath];
    }
    const std::uint64_t undoGenerationBefore = ctx.animationGraphEdit.generation;

    // 編集対象レイヤーを選ばせ、以降の描画中だけそのグラフへ差し替える。
    DrawLayerSelector(ctx, animator, allowEditing);
    LayerGraphScope layerScope(animator, m_editingLayer);

    ClearInvalidSelection(animator);
    ImGui::BeginDisabled(!allowEditing);
    ImGui::TextUnformatted(
        util::path_util::GetFilename(docPath).c_str());
    ImGui::SameLine();
    if (m_openBlendTreeState < 0 && ImGui::Button(LOC("+ Node"))) {
        AddState(ctx, animator, "NewNode");
    }
    DrawBlendTreeBreadcrumb(animator);
    // 保存操作は他のアセット型と揃える (.tex / .mask / .terrain と同じく Ctrl+S も効く)。
    const bool controllerDirty =
        ctx.animationControllerDirty || AssetDirtyRegistry::IsDirty(docPath);
    ImGui::SameLine();
    const bool savePressed = ImGui::Button(LOC("Save Controller"));
    const bool saveShortcut =
        allowEditing && controllerDirty &&
        ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_S);
    if (savePressed || saveShortcut) {
        // LayerGraphScope は描画中の states を選択 Layerへ差し替えているため、
        // 保存時だけ必ず Base + layers の正規形へ戻す。これをしないと空の新規 Layerを
        // 選択して保存した瞬間、Base Layer が空の Controller として書き出される。
        layerScope.Restore();
        const bool saved = SaveAnimatorControllerWithLayout(ctx, docPath, animator);
        layerScope.Reapply();
        if (saved) {
            ctx.animationControllerDirty = false;
            AssetDirtyRegistry::MarkClean(docPath);
            ctx.requests.Post(request::RefreshAssetBrowser{});
            if (ctx.activeScene) {
                asset::AnimatorControllerAsset controller;
                if (asset::LoadAnimatorControllerAsset(docPath, controller)) {
                    const std::string savedPath =
                        NormalizeAssetPath(docPath);
                    for (auto [sceneAnimator] :
                         ctx.activeScene->View<scene::AnimatorComponent>()) {
                        if (NormalizeAssetPath(sceneAnimator.controllerPath) == savedPath) {
                            scene::ApplyAnimatorControllerAsset(
                                controller, sceneAnimator);
                            sceneAnimator.loadedControllerPath =
                                sceneAnimator.controllerPath;
                        }
                    }
                }
            }
        } else {
            // 失敗を必ず言う: 以前は else が無く、書き込みに失敗してもログもトーストも出なかった。
            // ユーザーからは「押しても保存できない」としか見えず、原因を絞る手がかりが残らない。
            FBZZ_LOG_ERROR("Animator Controller save failed: %s", docPath.c_str());
            Toast::Error(LOCT("Failed to save ") +
                         util::path_util::GetFilename(docPath));
        }
    }
    // 未保存であることを常に見せる。Material の "Modified" / "Saved" 表示と同じ規約。
    ImGui::SameLine();
    if (controllerDirty) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("Modified"));
    } else {
        ImGui::TextDisabled("%s", LOCT("Saved"));
    }

    // 掴んでいるノード数。Delete の対象と一致する。
    if (m_selectedStateNames.size() > 1) {
        ImGui::SameLine();
        ImGui::TextDisabled(LOCT("| %zu selected"), m_selectedStateNames.size());
    }

    // ドキュメントを閉じてシーン内 Animator の編集モードへ戻る。
    // 「開く」を明示にした以上、「閉じる」も明示の操作として要る。
    ImGui::SameLine();
    if (ImGui::SmallButton(LOC("Close"))) {
        if (controllerDirty) {
            // 破棄はしない。閉じる前に保存を促す (誤操作で作業を失わせない)。
            Toast::Warning(LOCT("Save the controller before closing."));
        } else {
            ctx.animationControllerEditorPath.clear();
            ctx.animationControllerEditor.reset();
            ctx.animationControllerDirty = false;
            ClearAnimationGraphSelection(ctx);
        }
    }
    DrawZoomControls();
    ImGui::Separator();
    DrawGraphCanvas(ctx, animator, docPath);
    ImGui::EndDisabled();

    if (CanPublishSelection()) {
        PublishControllerSelection(ctx, docPath);
    }

    // Undo は正規形同士で比較する。描画用の差し替えを編集として記録しない。
    layerScope.Restore();

    if (allowEditing) {
        TrackAnimationGraphUndo(
            ctx,
            docPath,
            {},
            ctx.animationControllerEditor,
            animator,
            undoBeforeAnimator,
            undoBeforeLayout,
            undoGenerationBefore);
    }
}

void AnimationGraphPanel::DrawSceneAnimator(EditorContext& ctx, bool allowEditing)
{
    scene::GameObject* go = ctx.GetSelectedGO();
    if (!go) {
        widgets::EmptyState(icons::Or(icons::kTimeline, nullptr),
                            LOCT("No Animator Controller is open"),
                            LOCT("Double-click a .animcontroller in the Asset Browser, "
                                 "or select a GameObject that has an AnimatorComponent."));
        return;
    }

    auto* animator = go->GetComponent<scene::AnimatorComponent>();
    if (!animator) {
        widgets::EmptyState(icons::Or(icons::kTimeline, nullptr),
                            LOCT("This GameObject has no Animator"),
                            LOCT("Add an AnimatorComponent in the Inspector to author states here."));
        return;
    }

    if (m_selectionOwnerInstanceId != go->instanceId) {
        m_selectionOwnerInstanceId = go->instanceId;
        ClearSelectionState();
        m_openBlendTreeStateName.clear();
        m_openBlendTreeState = -1;
        m_selectedMotion = -1;
        m_pendingTransitionKind = NodeKind::None;
        m_pendingTransitionFromName.clear();
        m_pendingTransitionFrom = -1;
        m_renamingStateName.clear();
        m_editingLayer.clear();
        ClearAnimationGraphSelection(ctx);
    }

    scene::AnimatorComponent undoBeforeAnimator;
    GraphLayout undoBeforeLayout;
    if (allowEditing) {
        // スナップショットは差し替え前 (Base Layer が入っている状態) で取る。
        undoBeforeAnimator = MakeAnimationGraphSnapshot(*animator);
        undoBeforeLayout = ctx.graphLayouts[go->instanceId];
    }
    const std::uint64_t undoGenerationBefore = ctx.animationGraphEdit.generation;

    // シーン上の Animator でも、編集対象レイヤーを切り替えられるようにする。
    DrawLayerSelector(ctx, *animator, allowEditing);
    LayerGraphScope layerScope(*animator, m_editingLayer);

    ClearInvalidSelection(*animator);
    ImGui::BeginDisabled(!allowEditing);
    DrawToolbar(ctx, *animator);
    DrawBlendTreeBreadcrumb(*animator);
    ImGui::Separator();

    DrawGraphCanvas(ctx, *animator, go->instanceId);
    ImGui::EndDisabled();
    if (CanPublishSelection()) {
        PublishSelection(ctx, *go);
    }

    // Undo 比較の前にレイヤーグラフを元へ戻す。
    layerScope.Restore();

    if (allowEditing) {
        TrackAnimationGraphUndo(
            ctx,
            go->instanceId,
            go->GetID(),
            {},
            *animator,
            undoBeforeAnimator,
            undoBeforeLayout,
            undoGenerationBefore);
    }
}

void AnimationGraphPanel::DrawBlendTreeBreadcrumb(const scene::AnimatorComponent& animator)
{
    if (m_openBlendTreeState >= 0 &&
        m_openBlendTreeState < static_cast<int>(animator.states.size())) {
        const std::string breadcrumbName =
            animator.states[static_cast<size_t>(m_openBlendTreeState)].name;
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("Base Layer"))) {
            m_openBlendTreeStateName.clear();
            m_openBlendTreeState = -1;
            m_selectedMotion = -1;
            m_graphCanvas.ClearSelection();
            m_graphCanvas.ResetView();
        }
        ImGui::SameLine();
        ImGui::TextDisabled("> %s", breadcrumbName.c_str());
    }
}

void AnimationGraphPanel::DrawGraphCanvas(
    EditorContext& ctx, scene::AnimatorComponent& animator, const std::string& graphKey)
{
    ImGui::BeginChild("##AnimationGraphRoot", ImVec2(0.0f, 0.0f), false);
    DrawParameterSidebar(ctx, animator);
    ImGui::SameLine();
    ImGui::BeginGroup();
    {
        FBZZ_PROFILE_SCOPE("AnimationGraphPanel::Canvas");
        if (m_openBlendTreeState >= 0) {
            DrawBlendTreeCanvas(ctx, animator, graphKey);
        } else {
            DrawNodeCanvas(ctx, animator, graphKey);
        }
    }
    ImGui::EndGroup();
    ImGui::EndChild();
}

void AnimationGraphPanel::PublishControllerSelection(EditorContext& ctx, const std::string& docPath) const
{
    EditorContext::AnimationGraphSelection selection;
    selection.assetPath = docPath;
    // BlendTree 内の Motion を選んでいる間は、親 State より優先して Inspector に渡す。
    if (m_openBlendTreeState >= 0 && m_selectedMotion >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::BlendTreeMotion;
        selection.stateIndex = m_openBlendTreeState;
        selection.motionIndex = m_selectedMotion;
    } else if (m_selectedLink.fromStateIndex == -2) {
        selection.type = EditorContext::AnimationGraphSelection::Type::AnyStateTransition;
        selection.transitionIndex = m_selectedLink.transitionIndex;
    } else if (m_selectedLink.fromStateIndex >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::Transition;
        selection.stateIndex = m_selectedLink.fromStateIndex;
        selection.transitionIndex = m_selectedLink.transitionIndex;
    } else if (m_selectedNode >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::State;
        selection.stateIndex = m_selectedNode;
    } else if (m_selectedAnyState) {
        selection.type = EditorContext::AnimationGraphSelection::Type::AnyState;
    }
    selection.layerName = m_editingLayer;
    selection.selectedCount = static_cast<int>(m_selectedStateNames.size());
    SelectAnimationGraphNode(ctx, std::move(selection));
}

void AnimationGraphPanel::OnAfterEnd(EditorContext& ctx)
{
    if (!WasContentRendered() || !visible) {
        ClearAnimationGraphSelection(ctx);
    }
}

void AnimationGraphPanel::PublishSelection(EditorContext& ctx,
                                           const scene::GameObject& gameObject) const
{
    EditorContext::AnimationGraphSelection selection;
    selection.entityId = gameObject.GetID();

    // BlendTree を開いているときは Motion 選択を Inspector へ公開する。
    if (m_openBlendTreeState >= 0 && m_selectedMotion >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::BlendTreeMotion;
        selection.stateIndex = m_openBlendTreeState;
        selection.motionIndex = m_selectedMotion;
    } else if (m_selectedLink.fromStateIndex == -2) {
        selection.type = EditorContext::AnimationGraphSelection::Type::AnyStateTransition;
        selection.transitionIndex = m_selectedLink.transitionIndex;
    } else if (m_selectedLink.fromStateIndex >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::Transition;
        selection.stateIndex = m_selectedLink.fromStateIndex;
        selection.transitionIndex = m_selectedLink.transitionIndex;
    } else if (m_selectedNode >= 0) {
        selection.type = EditorContext::AnimationGraphSelection::Type::State;
        selection.stateIndex = m_selectedNode;
    } else if (m_selectedAnyState) {
        selection.type = EditorContext::AnimationGraphSelection::Type::AnyState;
    }
    selection.layerName = m_editingLayer;
    SelectAnimationGraphNode(ctx, std::move(selection));
}

} // namespace fbzz::editor
