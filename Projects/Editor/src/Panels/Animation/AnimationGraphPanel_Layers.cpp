/// @file    AnimationGraphPanel_Layers.cpp
/// @brief   Animation Graph のレイヤー選択とレイヤー合成の可視化。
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

/// @note 合成ビューが使うスケルトン。.animcontroller 単体を開いているときは GameObject が無いので、
/// @note マスクが覚えている作成元 FBX を最後の頼りにする。
const asset::Skeleton* ResolveCompositionSkeleton(EditorContext& ctx,
                                                  const scene::AnimatorComponent& animator)
{
    const auto skeletonOfObject = [](scene::GameObject* object) -> const asset::Skeleton* {
        if (!object) {
            return nullptr;
        }
        auto* smr = object->GetComponent<scene::SkinnedMeshRenderer>();
        if (!smr) {
            for (int i = 0, n = object->GetChildCount(); i < n && !smr; ++i)
                if (scene::GameObject* child = object->GetChild(i)) {
                    smr = child->GetComponent<scene::SkinnedMeshRenderer>();
                }
        }
        if (!smr) {
            return nullptr;
        }
        if (!smr->model && !smr->modelPath.empty()) {
            smr->model = asset::AssetManager::LoadAndGet<asset::Model>(smr->modelPath);
        }
        return smr->model ? smr->model->skeleton.get() : nullptr;
    };

    if (const asset::Skeleton* fromSelection = skeletonOfObject(ctx.GetSelectedGO())) {
        return fromSelection;
    }

    const auto skeletonOfMask = [](const std::string& maskPath) -> const asset::Skeleton* {
        if (maskPath.empty()) {
            return nullptr;
        }
        asset::AvatarMaskAsset mask;
        if (!asset::LoadAvatarMaskAsset(asset::AssetManager::ResolveAssetPath(maskPath), mask)) {
            return nullptr;
        }
        if (mask.skeletonSourcePath.empty()) {
            return nullptr;
        }
        const auto model = asset::AssetManager::LoadAndGet<asset::Model>(mask.skeletonSourcePath);
        return model ? model->skeleton.get() : nullptr;
    };

    if (const asset::Skeleton* fromBase = skeletonOfMask(animator.baseLayerMask.path)) {
        return fromBase;
    }
    for (const auto& layer : animator.layers)
        if (const asset::Skeleton* fromLayer = skeletonOfMask(layer.mask.path)) {
            return fromLayer;
        }
    return nullptr;
}

/// @note バーの内訳を数字で読む用。Additive は取り分を持たないので倍率として別に並べる。
std::string BuildCompositionTooltip(const std::vector<maskaudit::LayerInfo>& layers,
                                    const maskaudit::BoneContribution& contribution)
{
    char line[128];
    std::snprintf(line, sizeof(line), LOCT("Base  %.0f%%"), contribution.baseShare * 100.0f);
    std::string tooltip = line;
    for (std::size_t i = 0; i < layers.size(); ++i) {
        if (layers[i].additive) {
            if (contribution.additiveGain[i] <= 0.001f) {
                continue;
            }
            std::snprintf(line, sizeof(line), "\n%s  +%.2fx (additive)",
                          layers[i].name.c_str(), contribution.additiveGain[i]);
        } else {
            if (contribution.share[i] <= 0.001f) {
                continue;
            }
            std::snprintf(line, sizeof(line), "\n%s  %.0f%%",
                          layers[i].name.c_str(), contribution.share[i] * 100.0f);
        }
        tooltip += line;
    }
    return tooltip;
}

} // namespace

/// @note 編集対象レイヤーを選ぶツールバー。Base Layer と各 AnimationLayer を切り替える。
/// @note 切り替え時は選択と BlendTree の掘り下げをリセットする (別グラフの添字を持ち越すと
/// @note 存在しないステートを指したまま描画する)。
void AnimationGraphPanel::DrawLayerSelector(
    EditorContext& ctx, scene::AnimatorComponent& animator, bool allowEditing)
{
    const auto resetSelection = [&]() {
        ClearSelectionState();
        m_selectedMotion = -1;
        m_openBlendTreeStateName.clear();
        m_openBlendTreeStateName.clear();
        m_openBlendTreeState = -1;
        m_pendingTransitionKind = NodeKind::None;
        m_pendingTransitionFromName.clear();
        m_pendingTransitionFrom = -1;
        m_renamingStateName.clear();
        m_layerRenameActive = false;
        m_layerRenameFocusPending = false;
        m_layerRenameError.clear();
        m_graphCanvas.ClearSelection();
        ClearAnimationGraphSelection(ctx);
    };

    if (const auto layerRemoved = ctx.requests.Take<request::AnimationGraphLayerRemoved>();
        layerRemoved && !layerRemoved->name.empty()) {
        if (m_editingLayer == layerRemoved->name) {
            m_editingLayer.clear();
            resetSelection();
        }
    }
    if (!ctx.animationGraphLayerFocus.empty()) {
        const std::string requestedLayer = ctx.animationGraphLayerFocus;
        ctx.animationGraphLayerFocus.clear();
        if (animator.FindLayer(requestedLayer) != nullptr &&
            m_editingLayer != requestedLayer) {
            m_editingLayer = requestedLayer;
            resetSelection();
        }
    }
    // 指しているレイヤーが消えていたら Base Layer へ戻し、古いレイヤーのステート選択も捨てる:
    // 名前だけ空にすると、残った stateIndex が Base Layer の同じ添字へ誤って適用され、
    // Mask 欄も別レイヤーの内容に見えてしまう。
    if (!m_editingLayer.empty() && animator.FindLayer(m_editingLayer) == nullptr) {
        m_editingLayer.clear();
        resetSelection();
    }

    ImGui::TextDisabled("%s", LOCT("Layer"));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200.0f);
    const char* preview = m_editingLayer.empty() ? "Base Layer" : m_editingLayer.c_str();
    if (ImGui::BeginCombo("##graph_layer", preview)) {
        if (ImGui::Selectable(LOC("Base Layer"), m_editingLayer.empty())) {
            if (!m_editingLayer.empty()) {
                m_editingLayer.clear();
                resetSelection();
            }
        }
        for (const auto& layer : animator.layers) {
            const bool selected = (layer.name == m_editingLayer);
            // "(no graph)" と書かない: ステートを持たず Slot だけで鳴らすレイヤーは «欠落» ではなく
            // 正しい使い方 (抜刀・被弾リアクションがこれ)。欠落に見えるラベルは要らないステートを
            // 足す方向へ誘導してしまう。マスク未指定は «全身に効く» という意味なので黙らせずに書く。
            char label[224];
            std::snprintf(label, sizeof(label), "%s  [%s %.0f%%]%s%s",
                          layer.name.c_str(),
                          layer.mode == scene::AnimationLayerMode::Additive ? "Additive" : "Override",
                          layer.weight * 100.0f,
                          layer.states.empty() ? "  (slot only)" : "",
                          layer.mask.path.empty() ? "  (no mask = full body)" : "");
            if (ImGui::Selectable(label, selected) && !selected) {
                m_editingLayer = layer.name;
                resetSelection();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(!allowEditing);
    if (ImGui::SmallButton(LOC("+ Layer"))) {
        scene::AnimationLayer layer;
        // 名前引き API (SetLayerWeight / PlaySlot / MCP) が壊れるため同名は避ける。
        layer.name = "Layer " + std::to_string(animator.layers.size() + 1);
        for (int suffix = 1; animator.FindLayer(layer.name) != nullptr && suffix < 1000; ++suffix) {
            layer.name = "Layer " + std::to_string(animator.layers.size() + 1 + suffix);
        }
        const std::string created = layer.name;
        animator.layers.push_back(std::move(layer));
        m_editingLayer = created;
        resetSelection();
        MarkDirty(ctx);
    }
    // レイヤーの並び順は Override の勝ち負けそのもの (後ろのレイヤーが前を上書きする)
    // なのに、今まで並べ替える手段が .animcontroller の直編集しか無かった。
    if (!m_editingLayer.empty()) {
        const auto moveLayer = [&](int delta) {
            const auto found = std::find_if(
                animator.layers.begin(), animator.layers.end(),
                [&](const scene::AnimationLayer& l) { return l.name == m_editingLayer; });
            if (found == animator.layers.end()) {
                return;
            }
            const auto index = static_cast<int>(std::distance(animator.layers.begin(), found));
            const int target = index + delta;
            if (target < 0 || target >= static_cast<int>(animator.layers.size())) {
                return;
            }
            std::swap(animator.layers[static_cast<std::size_t>(index)],
                      animator.layers[static_cast<std::size_t>(target)]);
            MarkDirty(ctx);
        };
        ImGui::SameLine();
        if (ImGui::SmallButton("^##graph_layer_up")) {
            moveLayer(-1);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Move one step earlier. Earlier layers are applied first and overwritten by later ones"));
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("v##graph_layer_down")) {
            moveLayer(1);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Move one step later. Later layers are stronger (they win on the same bone)"));
        }
    }
    if (!m_editingLayer.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton(LOC("- Layer"))) {
            const std::string target = m_editingLayer;
            animator.layers.erase(
                std::remove_if(animator.layers.begin(), animator.layers.end(),
                    [&](const scene::AnimationLayer& l) { return l.name == target; }),
                animator.layers.end());
            m_editingLayer.clear();
            resetSelection();
            MarkDirty(ctx);
        }
    }
    ImGui::EndDisabled();

    // Layer 名は Graph の表示対象そのものなので、入力途中に即時変更すると
    // m_editingLayer が古い名前を指し続けて Base Layer へ誤フォールバックする。
    // そのため入力は専用バッファへ保持し、Apply の瞬間だけ定義へ反映する。
    if (!m_editingLayer.empty()) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!allowEditing);
        if (!m_layerRenameActive) {
            if (ImGui::SmallButton(LOC("Rename Layer"))) {
                if (const scene::AnimationLayer* layer = animator.FindLayer(m_editingLayer)) {
                    std::snprintf(m_layerRenameBuffer,
                                  sizeof(m_layerRenameBuffer),
                                  "%s",
                                  layer->name.c_str());
                    m_layerRenameActive = true;
                    m_layerRenameFocusPending = true;
                    m_layerRenameError.clear();
                }
            }
        } else {
            ImGui::SetNextItemWidth(180.0f);
            if (m_layerRenameFocusPending) {
                ImGui::SetKeyboardFocusHere();
                m_layerRenameFocusPending = false;
            }
            const bool enterRename = ImGui::InputText(
                "##graph_layer_rename_input",
                m_layerRenameBuffer,
                sizeof(m_layerRenameBuffer),
                ImGuiInputTextFlags_EnterReturnsTrue);
            ImGui::SameLine();
            const bool applyRename =
                enterRename || ImGui::SmallButton(LOC("Apply##graph_layer_rename_apply"));
            ImGui::SameLine();
            const bool cancelRename = ImGui::SmallButton(LOC("Cancel##graph_layer_rename_cancel"));
            if (applyRename) {
                const std::string oldName = m_editingLayer;
                RenameLayer(ctx, animator, oldName, m_layerRenameBuffer);
            }
            if (cancelRename) {
                m_layerRenameActive = false;
                m_layerRenameFocusPending = false;
                m_layerRenameError.clear();
            }
        }
        ImGui::EndDisabled();
        if (!m_layerRenameError.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger),
                               "%s",
                               m_layerRenameError.c_str());
        }
    }

    // 選択中レイヤーの要点 (weight / mode / mask) をその場で調整できるようにする。
    if (scene::AnimationLayer* layer = animator.FindLayer(m_editingLayer)) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120.0f);
        // Additive だけ 1.0 より上を許す。差分の倍率なので、クリップの振れ幅が
        // 足りないときの誇張がここで完結する。
        const float weightMax = layer->mode == scene::AnimationLayerMode::Additive
            ? scene::MAX_LAYER_WEIGHT : 1.0f;
        if (ImGui::SliderFloat("##layer_weight", &layer->weight, 0.0f, weightMax, "w %.2f")) {
            MarkDirty(ctx);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(110.0f);
        static constexpr const char* kModeNames[] = { "Override", "Additive" };
        int modeIndex = static_cast<int>(layer->mode);
        if (widgets::ItemCombo("##layer_mode", &modeIndex, kModeNames, 2)) {
            layer->mode = static_cast<scene::AnimationLayerMode>(modeIndex);
            if (layer->mode == scene::AnimationLayerMode::Override) {
                layer->weight = std::min(layer->weight, 1.0f);
            }
            MarkDirty(ctx);
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        if (widgets::AssetPathField("##layer_mask", layer->mask.path, ".mask", ctx.projectRoot)) {
            layer->mask.Invalidate();
            MarkDirty(ctx);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("A .mask asset that decides which bones this layer affects"));
        }
    }

    ImGui::SameLine();
    if (ImGui::SmallButton(m_showComposition ? LOC("Composition v") : LOC("Composition >"))) {
        m_showComposition = !m_showComposition;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(LOCT("Shows, per bone, who owns what %% after stacking all layers"));
    }

    DrawLayerComposition(ctx, animator);
    ImGui::Separator();
}

/// @note レイヤーの色。積み上げバーとオーナー表示で同じ色を使う。
/// @note 固定パレットにする: レイヤーは 2〜5 本しかなく、色が毎フレーム変わると
/// @note       「どの帯がどのレイヤーか」を目で追えない。並び順で決め打つ。
static ImU32 CompositionLayerColor(std::size_t index, bool additive)
{
    static constexpr ImU32 OVERRIDE_COLORS[] = {
        IM_COL32(104, 186, 255, 255), IM_COL32(126, 226, 158, 255),
        IM_COL32(246, 186, 92, 255),  IM_COL32(214, 140, 255, 255),
        IM_COL32(255, 138, 138, 255),
    };
    static constexpr ImU32 ADDITIVE_COLORS[] = {
        IM_COL32(92, 150, 200, 255),  IM_COL32(100, 178, 128, 255),
        IM_COL32(196, 150, 78, 255),  IM_COL32(170, 116, 200, 255),
        IM_COL32(200, 112, 112, 255),
    };
    const auto& palette = additive ? ADDITIVE_COLORS : OVERRIDE_COLORS;
    constexpr std::size_t count = sizeof(OVERRIDE_COLORS) / sizeof(OVERRIDE_COLORS[0]);
    return palette[index % count];
}

void AnimationGraphPanel::DrawLayerComposition(
    EditorContext& ctx, scene::AnimatorComponent& animator)
{
    if (!m_showComposition) {
        return;
    }

    const asset::Skeleton* skeleton = ResolveCompositionSkeleton(ctx, animator);
    if (!skeleton || skeleton->nodes.empty()) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
            LOCT("Cannot resolve the skeleton. Select a GameObject with a SkinnedMeshRenderer, or set the Skeleton Source of the .mask."));
        return;
    }

    // マスクの読み込みはここで行われる (編集中は AnimatorSystem が読まないため)。
    const std::vector<maskaudit::LayerInfo> layers = maskaudit::CollectLayers(animator);
    if (layers.empty()) {
        ImGui::TextDisabled(LOCT("There are no layers. The Base Layer drives the whole body at 100%%."));
        return;
    }

    const std::vector<maskaudit::Issue> issues = maskaudit::Audit(*skeleton, layers);

    // 検証結果
    int warningCount = 0;
    for (const auto& issue : issues)
        if (issue.severity == maskaudit::Severity::Warning) {
            ++warningCount;
        }

    if (issues.empty()) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Success),
                           LOCT("No layer composition problems found."));
    } else {
        char header[96];
        std::snprintf(header, sizeof(header), LOCT("Issues  %d warning / %d info###mask_issues"),
                      warningCount, static_cast<int>(issues.size()) - warningCount);
        if (ImGui::CollapsingHeader(header, ImGuiTreeNodeFlags_DefaultOpen)) {
            for (const auto& issue : issues) {
                const bool warning = issue.severity == maskaudit::Severity::Warning;
                ImGui::TextColored(
                    EditorTheme::Color(warning ? ThemeColor::Warning : ThemeColor::TextMuted),
                    "%s", warning ? "[!]" : "[i]");
                ImGui::SameLine();
                widgets::TextWrapped("%s : %s", issue.layerName.c_str(), issue.message.c_str());
            }
        }
    }

    // 凡例
    // 名前をクリックすると、そのレイヤーのマスクを 3D プレビューへ送る。
    ImDrawList* legendList = ImGui::GetWindowDrawList();
    const auto legendSwatch = [&](ImU32 color, const char* label, const std::string& maskPath) {
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetTextLineHeight();
        legendList->AddRectFilled(pos, { pos.x + height, pos.y + height }, color, 2.0f);
        ImGui::Dummy({ height, height });
        ImGui::SameLine(0.0f, 4.0f);
        if (maskPath.empty()) {
            ImGui::TextDisabled("%s", label);
        } else {
            if (ImGui::SmallButton(label)) {
                RequestAnimationMaskPreview(ctx, maskPath);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                ImGui::SetTooltip(LOCT("View this layer's mask in Animation Mask Preview\n"
                                       "%s"),
                                  maskPath.c_str());
        }
        ImGui::SameLine(0.0f, 12.0f);
    };
    legendSwatch(IM_COL32(96, 100, 112, 255), "(base)", {});
    for (std::size_t i = 0; i < layers.size(); ++i) {
        if (layers[i].additive) {
            continue;
        }
        // レイヤー名が空でもボタン ID が衝突しないように添字で分ける。
        ImGui::PushID(static_cast<int>(i));
        legendSwatch(CompositionLayerColor(i, false),
                     layers[i].name.empty() ? "(unnamed)" : layers[i].name.c_str(),
                     layers[i].maskPath);
        ImGui::PopID();
    }
    ImGui::NewLine();

    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputTextWithHint("##composition_filter", LOCT("Filter bones"),
                             m_compositionFilter, sizeof(m_compositionFilter));
    ImGui::SameLine();
    ImGui::Checkbox(LOC("Only bones Base keeps"), &m_compositionIssuesOnly);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
        ImGui::SetTooltip(LOCT("Shows only bones that no layer owns 100%%"));
    }

    const std::string filter = util::StringUtils::ToLower(m_compositionFilter);

    // ボーンごとの持ち分
    if (ImGui::BeginTable("##composition", 4,
            ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV,
            ImVec2(0.0f, 220.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Bone", ImGuiTableColumnFlags_WidthFixed, 190.0f);
        ImGui::TableSetupColumn(LOC("Composition"), ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn(LOC("Base"), ImGuiTableColumnFlags_WidthFixed, 52.0f);
        ImGui::TableSetupColumn(LOC("Owner"), ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableHeadersRow();

        for (int i = 0; i < static_cast<int>(skeleton->nodes.size()); ++i) {
            const auto& node = skeleton->nodes[static_cast<std::size_t>(i)];
            const std::string path = asset::BuildSkeletonNodePath(*skeleton, i);
            const maskaudit::BoneContribution contribution =
                maskaudit::Evaluate(layers, path, node.name);

            if (m_compositionIssuesOnly && contribution.baseShare <= 0.05f) {
                continue;
            }
            if (!filter.empty() &&
                util::StringUtils::ToLower(node.name).find(filter) == std::string::npos) {
                continue;
            }

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            // 階層の深さぶんだけ字下げして、どこの骨かを読めるようにする。
            const int depth = static_cast<int>(std::count(path.begin(), path.end(), '/'));
            ImGui::Dummy({ static_cast<float>(std::min(depth, 8)) * 8.0f, 0.0f });
            ImGui::SameLine(0.0f, 0.0f);
            ImGui::TextUnformatted(node.name.c_str());

            ImGui::TableNextColumn();
            const ImVec2 barPos = ImGui::GetCursorScreenPos();
            const float barWidth = (std::max)(ImGui::GetContentRegionAvail().x - 4.0f, 24.0f);
            const float barHeight = ImGui::GetTextLineHeight();
            ImDrawList* drawList = ImGui::GetWindowDrawList();
            float cursorX = barPos.x;
            const auto segment = [&](float ratio, ImU32 color) {
                if (ratio <= 0.001f) {
                    return;
                }
                const float width = barWidth * ratio;
                drawList->AddRectFilled({ cursorX, barPos.y },
                                        { cursorX + width, barPos.y + barHeight }, color);
                cursorX += width;
            };
            segment(contribution.baseShare, IM_COL32(96, 100, 112, 255));
            for (std::size_t li = 0; li < layers.size(); ++li) {
                segment(contribution.share[li], CompositionLayerColor(li, false));
            }
            drawList->AddRect(barPos, { barPos.x + barWidth, barPos.y + barHeight },
                              IM_COL32(24, 26, 32, 180));
            ImGui::Dummy({ barWidth, barHeight });
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", BuildCompositionTooltip(layers, contribution).c_str());
            }

            ImGui::TableNextColumn();
            // Base が残っているほど強く出す。ここが上半身で 0 でなければ設定が効いていない。
            ImGui::TextColored(contribution.baseShare > 0.05f
                    ? EditorTheme::Color(ThemeColor::Warning)
                    : EditorTheme::Color(ThemeColor::TextMuted),
                "%3.0f%%", contribution.baseShare * 100.0f);

            ImGui::TableNextColumn();
            if (contribution.owner < 0) {
                ImGui::TextDisabled("%s", LOCT("(base)"));
            } else {
                ImGui::TextUnformatted(layers[static_cast<std::size_t>(contribution.owner)].name.c_str());
            }
        }
        ImGui::EndTable();
    }
}

} // namespace fbzz::editor
