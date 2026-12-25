/// @file    InspectorAvatarMaskHierarchy.cpp
/// @brief   Avatar Mask のボーン階層ツリー (検索・範囲選択・枝の一括ルール・実効 weight) の描画。
/// @author  Hasegawa Jin
/// @date    2026-12-07
#include "InspectorAvatarMaskEditor.hpp"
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
#include <Engine/Application.hpp>
#include <Engine/Asset/Data/DataAsset.hpp>
#include <Engine/Asset/Data/DataAssetRegistry.hpp>
#include <Editor/Script/Managed/ManagedDataAssetEditor.hpp>
#include <Editor/UI/Localization.hpp>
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

namespace fbzz::editor::inspector_mask {

namespace {

/// @brief 文字列を小文字へ変換した複製を返す。
/// @param[in] value 元の文字列。
std::string LowerCopy(std::string value)
{
    return util::StringUtils::ToLower(value);
}

const char* RuleLabel(MaskRuleState state)
{
    switch (state) {
    case MaskRuleState::Include:
        return "✓";
    case MaskRuleState::Exclude:
        return "×";
    case MaskRuleState::Mixed:
        return "~";
    case MaskRuleState::Inherit:
        return "-";
    }
    return "-";
}
const char* RuleName(MaskRuleState state)
{
    switch (state) {
    case MaskRuleState::Include:
        return "Included";
    case MaskRuleState::Exclude:
        return "Excluded";
    case MaskRuleState::Mixed:
        return "Mixed";
    case MaskRuleState::Inherit:
        return "Inherited";
    }
    return "Inherited";
}
ImVec4 MixColor(ImVec4 a, ImVec4 b, float amount)
{
    const float t = std::clamp(amount, 0.0f, 1.0f);
    return ImVec4(
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t,
        a.w + (b.w - a.w) * t);
}
ImVec4 WeightColor(float weight)
{
    // 0.0 = 危険色、0.5 = 注意色、1.0 = 有効色の信号機配色にする。薄い灰色だと
    // 「除外」と「未設定」を見分けにくく、メッシュ Preview の色とも対応しなかった。
    if (weight < 0.5f) {
        return MixColor(EditorTheme::Color(ThemeColor::Danger),
                        EditorTheme::Color(ThemeColor::Warning), weight * 2.0f);
    }
    return MixColor(EditorTheme::Color(ThemeColor::Warning),
                    EditorTheme::Color(ThemeColor::Success),
                    (weight - 0.5f) * 2.0f);
}
ImVec4 StateColor(MaskRuleState state, float effectiveWeight)
{
    switch (state) {
    case MaskRuleState::Include:
        return EditorTheme::Color(ThemeColor::Success);
    case MaskRuleState::Exclude:
        return EditorTheme::Color(ThemeColor::Danger);
    case MaskRuleState::Mixed:
        return EditorTheme::Color(ThemeColor::Warning);
    case MaskRuleState::Inherit:
        // 親の Include を継承して効いているノードは青、未適用はミュート。
        return effectiveWeight > 0.001f
            ? EditorTheme::Color(ThemeColor::Accent)
            : EditorTheme::Color(ThemeColor::TextMuted);
    }
    return EditorTheme::Color(ThemeColor::TextMuted);
}

/// @brief 同じボーンに複数のエントリが当たるとき、件数と一致内訳のツールチップを描く。
/// @param[in] mask     評価するマスク。
/// @param[in] path     ボーンパス。
/// @param[in] boneName ボーン名。
void DrawDuplicateMatchBadge(const asset::AvatarMaskAsset& mask, const std::string& path, const std::string& boneName)
{
    if (const auto matches =
            asset::MatchAvatarMaskEntries(mask, path, boneName);
        matches.size() > 1) {
        ImGui::SameLine(0.0f, 6.0f);
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           "x%d", static_cast<int>(matches.size()));
        if (ImGui::IsItemHovered()) {
            std::string tooltip = std::to_string(matches.size())
                + LOCT(" entries match (the top one wins):");
            for (std::size_t m = 0; m < matches.size(); ++m) {
                const auto& match = matches[m];
                const auto& matched =
                    mask.entries[static_cast<size_t>(match.entryIndex)];
                char line[320];
                std::snprintf(line, sizeof(line),
                    "\n%s %s  w %.2f depth %d  → %.2f",
                    m == 0 ? "->" : "  ",
                    matched.bonePath.c_str(), matched.weight,
                    matched.blendDepth, match.weight);
                tooltip += line;
            }
            if (matches.size() > 1) {
                tooltip += LOCT("\n"
                                "\n"
                                "Entries that do not win never take effect.");
            }
            ImGui::SetTooltip("%s", tooltip.c_str());
        }
    }
}

} // namespace

void AvatarMaskEditor::DrawDropZone(const char* label, MaskRuleState state)
{
    ImGui::Button(label, { ImGui::GetContentRegionAvail().x, 30.0f });
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload =
                ImGui::AcceptDragDropPayload("FBZZ_MASK_BONE_PATH")) {
            const size_t size = payload->DataSize > 0
                ? static_cast<size_t>(payload->DataSize - 1) : 0;
            SetRule(std::string(static_cast<const char*>(payload->Data), size), state);
            m_dirty = true;
        }
        ImGui::EndDragDropTarget();
    }
}

void AvatarMaskEditor::CollectNodes(int nodeIndex, std::vector<bool>& visited)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(m_skeleton->nodes.size())
        || visited[static_cast<size_t>(nodeIndex)]) {
        return;
    }
    visited[static_cast<size_t>(nodeIndex)] = true;
    m_flatNodes.push_back(nodeIndex);
    for (const int child : m_skeleton->nodes[static_cast<size_t>(nodeIndex)].children) {
        CollectNodes(child, visited);
    }
}

bool AvatarMaskEditor::IsNodeVisible(int nodeIndex)
{
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(m_skeleton->nodes.size())) {
        return false;
    }
    const auto& node = m_skeleton->nodes[static_cast<size_t>(nodeIndex)];
    const std::string path = NodePath(nodeIndex);
    const std::string lowerName = LowerCopy(node.name);
    const bool matchesSearch = m_searchText.empty()
        || lowerName.find(m_searchText) != std::string::npos
        || LowerCopy(path).find(m_searchText) != std::string::npos;
    const bool isChanged = RuleState(path) != MaskRuleState::Inherit;
    if ((matchesSearch && (!m_state.changedOnly || isChanged))) {
        return true;
    }
    return std::any_of(node.children.begin(), node.children.end(), [&](const int child) {
        return IsNodeVisible(child);
    });
}

AvatarMaskEditor::BranchWeightFlags AvatarMaskEditor::CollectBranchWeights(int nodeIndex)
{
    BranchWeightFlags result;
    if (nodeIndex < 0 || nodeIndex >= static_cast<int>(m_skeleton->nodes.size())) {
        return result;
    }
    if (m_branchWeightCached[static_cast<size_t>(nodeIndex)]) {
        return m_branchWeights[static_cast<size_t>(nodeIndex)];
    }
    const auto& branchNode = m_skeleton->nodes[static_cast<size_t>(nodeIndex)];
    const std::string branchPath = NodePath(nodeIndex);
    const float branchWeight = asset::EvaluateAvatarMaskWeight(m_mask, branchPath, branchNode.name);
    result.hasIncluded = branchWeight > 0.001f;
    result.hasExcluded = !result.hasIncluded;
    for (const int child : branchNode.children) {
        const BranchWeightFlags childFlags = CollectBranchWeights(child);
        result.hasIncluded = result.hasIncluded || childFlags.hasIncluded;
        result.hasExcluded = result.hasExcluded || childFlags.hasExcluded;
    }
    m_branchWeights[static_cast<size_t>(nodeIndex)] = result;
    m_branchWeightCached[static_cast<size_t>(nodeIndex)] = true;
    return result;
}

MaskRuleState AvatarMaskEditor::DisplayState(int nodeIndex)
{
    const BranchWeightFlags branch = CollectBranchWeights(nodeIndex);
    if (branch.hasIncluded && branch.hasExcluded) {
        return MaskRuleState::Mixed;
    }
    return RuleState(NodePath(nodeIndex));
}

void AvatarMaskEditor::NextRule(MaskRuleState state, int nodeIndex)
{
    const MaskRuleState next = CycleRuleState(state);
    if (ImGui::GetIO().KeyShift && m_state.anchorNode >= 0) {
        const auto anchor = std::find(m_flatNodes.begin(), m_flatNodes.end(), m_state.anchorNode);
        const auto current = std::find(m_flatNodes.begin(), m_flatNodes.end(), nodeIndex);
        if (anchor != m_flatNodes.end() && current != m_flatNodes.end()) {
            const auto first = std::min(anchor, current);
            const auto last = std::max(anchor, current);
            for (auto it = first; it != last + 1; ++it) {
                SetNodeRule(*it, next);
            }
            return;
        }
    }
    ApplyBranchRule(nodeIndex, next);
}

void AvatarMaskEditor::DrawNode(int nodeIndex, int depth)
{
    if (!IsNodeVisible(nodeIndex)) {
        return;
    }
    const auto& node = m_skeleton->nodes[static_cast<size_t>(nodeIndex)];
    const std::string path = NodePath(nodeIndex);
    const MaskRuleState state = DisplayState(nodeIndex);
    const float effectiveWeight =
        asset::EvaluateAvatarMaskWeight(m_mask, path, node.name);
    const std::string lowerPath = LowerCopy(path);
    const bool matchesSearch = !m_searchText.empty()
        && (LowerCopy(node.name).find(m_searchText) != std::string::npos
            || lowerPath.find(m_searchText) != std::string::npos);
    // SpanAvailWidth はテーブルの固定操作列まで TreeNode の矩形に含めるため、
    // 長いノード名が Weight 入力欄の上へ描画される。ノード列のクリップに任せる。
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow;
    if (node.children.empty()) {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    if (!m_searchText.empty() || m_state.changedOnly) {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }
    if (matchesSearch || m_state.selectedPath == path) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    // TreePush はテーブル全体の横幅を狭めて固定操作列へ侵入するため使わず、
    // Bone 列の中だけへ深さを描画する。これで深い階層でも Weight 列を守る。
    flags |= ImGuiTreeNodeFlags_NoTreePushOnOpen;

    const ImVec4 nodeColor = StateColor(state, effectiveWeight);
    bool open = false;
    bool clicked = false;
    ImGui::PushID(path.c_str());
    if (ImGui::BeginTable("##mask_node_row", 4,
                          ImGuiTableFlags_SizingStretchProp |
                          ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("##mask_node_label", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("##mask_node_state",
                                ImGuiTableColumnFlags_WidthFixed, 38.0f);
        ImGui::TableSetupColumn("##mask_node_weight",
                                 ImGuiTableColumnFlags_WidthFixed, 104.0f);
        ImGui::TableSetupColumn("##mask_node_state_name",
                                 ImGuiTableColumnFlags_WidthFixed, 96.0f);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const float rowStartX = ImGui::GetCursorPosX();
        ImGui::SetCursorPosX(rowStartX +
                             depth * ImGui::GetStyle().IndentSpacing);
        ImGui::PushStyleColor(ImGuiCol_Text, nodeColor);
        open = ImGui::TreeNodeEx(path.c_str(), flags, "%s", node.name.c_str());
        ImGui::PopStyleColor();
        clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        if (ImGui::BeginPopupContextItem()) {
            if (ImGui::MenuItem(LOC("Include branch"))) {
                ApplyBranchRule(nodeIndex, MaskRuleState::Include);
                m_dirty = true;
            }
            if (ImGui::MenuItem(LOC("Exclude branch"))) {
                ApplyBranchRule(nodeIndex, MaskRuleState::Exclude);
                m_dirty = true;
            }
            if (ImGui::MenuItem(LOC("Reset branch"))) {
                ApplyBranchRule(nodeIndex, MaskRuleState::Inherit);
                m_dirty = true;
            }
            ImGui::Separator();
            ImGui::TextDisabled(LOCT("Path: %s"), path.c_str());
            ImGui::EndPopup();
        }

        ImGui::TableNextColumn();
        ImVec4 statusButtonColor = nodeColor;
        statusButtonColor.w = 0.22f;
        ImVec4 statusButtonHover = nodeColor;
        statusButtonHover.w = 0.38f;
        ImVec4 statusButtonActive = nodeColor;
        statusButtonActive.w = 0.55f;
        ImGui::PushStyleColor(ImGuiCol_Button, statusButtonColor);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, statusButtonHover);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, statusButtonActive);
        if (ImGui::Button(RuleLabel(state), ImVec2(-FLT_MIN, 0.0f))) {
            NextRule(state, nodeIndex);
            m_state.anchorNode = nodeIndex;
            m_dirty = true;
        }
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip("%s\n%s", RuleName(state), path.c_str());
        }

        ImGui::TableNextColumn();
        float editedWeight = effectiveWeight;
        ImGui::PushStyleColor(ImGuiCol_Text, WeightColor(effectiveWeight));
        ImGui::SetNextItemWidth(-FLT_MIN);
        const bool weightEdited = ImGui::InputFloat(
            "##weight", &editedWeight, 0.01f, 0.1f, "%.2f");
        if (weightEdited) {
            // ImGui の直接入力・ステップ操作・貼り付けのどの経路でも、
            // NaN や上限超過を .mask へ渡さず 0..1 に確定させる。
            editedWeight = std::isfinite(editedWeight)
                ? std::clamp(editedWeight, 0.0f, 1.0f)
                : effectiveWeight;
            SetRule(path,
                    editedWeight > 0.001f
                        ? MaskRuleState::Include : MaskRuleState::Exclude,
                    editedWeight);
            m_dirty = true;
            m_state.selectedPath = path;
            SetAnimationMaskPreviewSelection(m_ctx, path);
        }
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort)) {
            ImGui::SetTooltip(LOCT("Enter the Weight directly (0.00-1.00)\n"
                                   "Changing an Inherited value creates an explicit rule"));
        }

        ImGui::TableNextColumn();
        ImGui::TextColored(nodeColor, "%s", RuleName(state));
        // 同じ骨に複数エントリが当たると、勝つのは specificity が最大の 1 件だけ。
        // 残りは一度も効かないまま .mask に残り続けるため、ここで見えるようにする。
        DrawDuplicateMatchBadge(m_mask, path, node.name);
        if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
            ImGui::SetDragDropPayload("FBZZ_MASK_BONE_PATH",
                                      path.c_str(), path.size() + 1);
            ImGui::TextUnformatted(path.c_str());
            ImGui::EndDragDropSource();
        }
        ImGui::EndTable();
    }
    if (open) {
        for (const int child : node.children) {
            DrawNode(child, depth + 1);
        }
    }
    ImGui::PopID();
    if (clicked) {
        m_state.selectedPath = path;
        SetAnimationMaskPreviewSelection(m_ctx, path);
    }
}

void AvatarMaskEditor::DrawHierarchyWarnings()
{
    int missingRuleCount = 0;
    for (const auto& entry : m_mask.entries) {
        if (entry.bonePath.find('/') == std::string::npos) {
            continue;
        }
        const bool found = std::any_of(m_flatNodes.begin(), m_flatNodes.end(),
            [&](int nodeIndex) {
                return NodePath(nodeIndex) == entry.bonePath;
            });
        if (!found) {
            ++missingRuleCount;
        }
    }
    if (m_sourceChanged && missingRuleCount > 0) {
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning),
                           LOCT("%d mask rule(s) no longer exist in this FBX."), missingRuleCount);
    }
}

void AvatarMaskEditor::DrawHierarchy()
{
    // エントリ一覧
    ImGui::SeparatorText(LOC("Hierarchy"));
    DrawDropZone(LOCT("Drop bone here to Include"), MaskRuleState::Include);
    DrawDropZone(LOCT("Drop bone here to Exclude"), MaskRuleState::Exclude);

    if (m_skeleton) {
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
        ImGui::InputTextWithHint("##mask_search", LOCT("Search bone name or path"),
                                 m_state.search, sizeof(m_state.search));
        ImGui::SameLine();
        ImGui::Checkbox(LOC("Changed only"), &m_state.changedOnly);

        m_flatNodes.clear();
        std::vector<bool> visited(m_skeleton->nodes.size(), false);
        for (int i = 0; i < static_cast<int>(m_skeleton->nodes.size()); ++i) {
            if (m_skeleton->nodes[static_cast<size_t>(i)].parentIndex < 0) {
                CollectNodes(i, visited);
            }
        }
        for (int i = 0; i < static_cast<int>(m_skeleton->nodes.size()); ++i) {
            CollectNodes(i, visited);
        }
        m_branchWeights.assign(m_skeleton->nodes.size(), BranchWeightFlags{});
        m_branchWeightCached.assign(m_skeleton->nodes.size(), false);
        m_searchText = LowerCopy(m_state.search);

        DrawHierarchyWarnings();
        // 1 本も拾えていないマスクは、レイヤーへ割り当てても何も動かさない。
        // 「設定はしてあるのに効かない」は画面から判別できないので、ここで名指しする。
        if (!m_mask.entries.empty() && !m_mask.defaultInclude &&
            maskaudit::CountMaskedBones(*m_skeleton, m_mask) == 0) {
            widgets::NoteText(LOCT("This mask matches none of the skeleton's bones. "
                     "A layer assigned to it moves nothing (check bone names/paths)."), EditorTheme::Color(ThemeColor::Danger));
        }

        ImGui::TextColored(EditorTheme::Color(ThemeColor::Success), "%s", LOCT("✓ Include"));
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Danger), "%s", LOCT("× Exclude"));
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::TextMuted), "%s", LOCT("- Inherit"));
        ImGui::SameLine();
        ImGui::TextColored(EditorTheme::Color(ThemeColor::Warning), "%s", LOCT("~ Mixed"));
        ImGui::SameLine();
        ImGui::TextDisabled(LOCT("| Weight: 0 red → 1 green | Shift+click to select a range"));
        ImGui::BeginChild("##mask_hierarchy", { 0.0f, 300.0f }, true);
        for (int i = 0; i < static_cast<int>(m_skeleton->nodes.size()); ++i)
            if (m_skeleton->nodes[static_cast<size_t>(i)].parentIndex < 0) {
                DrawNode(i, 0);
            }
        ImGui::EndChild();
    } else if (!m_mask.skeletonSourcePath.empty()) {
        widgets::NoteText(LOCT("Could not load the skeleton."));
    } else {
        widgets::NoteText(LOCT("Specify an FBX as the Skeleton Source."));
    }
}

} // namespace fbzz::editor::inspector_mask
