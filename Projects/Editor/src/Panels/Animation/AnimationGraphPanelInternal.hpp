/// @file    AnimationGraphPanelInternal.hpp
/// @brief   Animation Graph パネルの翻訳単位間で共有する補助関数・定数・型の宣言。src 配下で閉じる内部ヘッダー。
/// @author  Hasegawa Jin
/// @date    2026-12-08
#pragma once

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

namespace fbzz::editor::animgraph {

inline constexpr float SIDEBAR_WIDTH = 260.0f;

/// @note 大きなステートマシンを一望するには Unity 同等の広いズームレンジが必要。
inline constexpr float MIN_CANVAS_ZOOM = 0.30f;

inline constexpr float MAX_CANVAS_ZOOM = 2.00f;

inline constexpr float ZOOM_STEP = 0.10f;

/// @name レイヤーグラフの一時差し替え
/// @note このパネルは 130 箇所以上で animator.states を直接触っている。全箇所を
/// @note 「今どのレイヤーか」で分岐させると条件が散る。
/// @note AnimationLayer は同じ型のステート配列を持つので、描画の前後で中身を入れ替えれば
/// @note パネル側は常に自分のグラフを見ているままでよい。デストラクタで必ず戻す。
struct LayerGraphScope {
    scene::AnimatorComponent* animator = nullptr;
    scene::AnimationLayer*    layer    = nullptr;
    scene::AnimatorComponent* ownerAnimator = nullptr;
    scene::AnimationLayer*    ownerLayer = nullptr;

    LayerGraphScope(scene::AnimatorComponent& a, const std::string& layerName)
    {
        // Base Layer は入れ替え不要
        if (layerName.empty()) {
            return;
        }
        layer = a.FindLayer(layerName);
        // 消えたレイヤーは Base Layer 扱い
        if (layer == nullptr) {
            return;
        }
        ownerAnimator = &a;
        ownerLayer = layer;
        animator = &a;
        Swap();
    }
    ~LayerGraphScope() { Restore(); }

    LayerGraphScope(const LayerGraphScope&) = delete;
    LayerGraphScope& operator=(const LayerGraphScope&) = delete;

    [[nodiscard]] bool Active() const { return animator != nullptr; }

    /// @note 差し替えを元へ戻す。二重呼び出ししても安全 (デストラクタと明示呼び出しの両立)。
    /// @note Undo のスナップショット比較は「元に戻した状態」で行う必要があるため、
    /// @note       スコープ終端を待たずに明示的に戻せる入口を用意する。
    void Restore()
    {
        if (animator == nullptr) {
            return;
        }
        Swap();
        animator = nullptr;
        layer = nullptr;
    }

    /// @note 保存など、AnimatorComponent 全体の定義を読む処理の前に一時的に元へ戻す。
    /// @note 差し替え中の animator.states は選択 Layer の内容なので、そのまま保存すると
    /// @note       選択 Layer が Base Layer として書き出される。保存後は表示を継続するため再適用する。
    void Reapply()
    {
        if (animator != nullptr || ownerAnimator == nullptr || ownerLayer == nullptr) {
            return;
        }
        animator = ownerAnimator;
        layer = ownerLayer;
        Swap();
    }

private:
    void Swap()
    {
        std::swap(animator->states, layer->states);
        std::swap(animator->anyStateTransitions, layer->anyStateTransitions);
        std::swap(animator->defaultStateName, layer->defaultStateName);
        // ランタイム表示 (現在ステートのハイライト) もレイヤー側を見せる。
        std::swap(animator->currentStateName, layer->runtime.currentStateName);
        std::swap(animator->blendToState, layer->runtime.blendToState);
        std::swap(animator->blendWeight, layer->runtime.blendWeight);
        std::swap(animator->stateTime, layer->runtime.stateTime);
    }
};

bool CanEditAnimationGraph(const EditorContext& ctx);

void MarkDirty(EditorContext& ctx);

scene::AnimatorComponent MakeAnimationGraphSnapshot(
    const scene::AnimatorComponent& source);

void TrackAnimationGraphUndo(EditorContext& ctx,
                             const std::string& owner,
                             scene::EntityID entityId,
                             const std::shared_ptr<scene::AnimatorComponent>& assetAnimator,
                             scene::AnimatorComponent& animator,
                             const scene::AnimatorComponent& beforeDraw,
                             const GraphLayout& beforeLayout,
                             std::uint64_t generationBefore);

bool IsAnimationSourceAsset(const std::string& path);

std::string StateNameFromAssetPath(const std::string& path);

int FindStateIndexByName(const scene::AnimatorComponent& animator, const std::string& name);

bool IsFloatCondition(scene::ConditionOp op);

bool DrawAnimationSource(EditorContext& ctx,
                         const char* label,
                         scene::AnimatorComponent& animator,
                         std::string& sourcePath);

const asset::AnimationClip* FindClip(const scene::AnimatorComponent& animator,
                                     const std::string& sourcePath,
                                     const std::string& clipName,
                                     int clipIndex);

float GetClipLength(const scene::AnimatorComponent& animator,
                    const std::string& sourcePath,
                    const std::string& clipName,
                    int clipIndex);

void EnsureSourceClipsLoaded(scene::AnimatorComponent& animator, const std::string& sourcePath);

bool DrawClipCombo(EditorContext& ctx,
                   const char* label,
                   scene::AnimatorComponent& animator,
                   const std::string& sourcePath,
                   std::string& clipName,
                   int& clipIndex);

bool HasFloatParameter(const scene::AnimatorComponent& animator, const std::string& name);

bool HasParameter(const scene::AnimatorComponent& animator, const std::string& name);

void DrawBlendTreeEditor(EditorContext& ctx,
                         scene::AnimatorComponent& animator,
                         scene::AnimationState& state);

bool RenameStateInGraph(EditorContext& ctx,
                        scene::AnimatorComponent& animator,
                        int stateIndex,
                        const std::string& oldName,
                        const std::string& newName,
                        const std::string& instanceId);

} // namespace fbzz::editor::animgraph
